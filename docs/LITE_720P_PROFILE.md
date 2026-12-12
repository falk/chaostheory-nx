# Switch Lite at fixed 1280×720

This is a historical measurement log. The build no longer includes the
experimental recompiler passes or their helper scripts. Commands and
timings below describe the builds used for each trial. The cleaned
build has not been timed on hardware.

The target is 60 FPS. Both the game thread and GPU must finish in 16.67 ms.
They run concurrently, so adding their times would overstate the shortfall.
These measurements cover the opening view of Lighthouse on the grey Switch
Lite on 2026-12-12. For comparison, see the [OLED profile](OLED_GAME_THREAD_PROFILE.md).

## Pixel shader binding on the game thread

The binding verification run averaged **47.41 FPS** at fixed 1280×720 and 4× filtering.
The game thread still needs to save about 3.65 ms per frame and the GPU
3.17 ms. Of 1,728 frames, 1,723 exceeded 17.5 ms.

| Binding implementation | Seconds | Frames | FPS | Game CPU ms | GPU ms | Render CPU ms | Capture ms |
| --- | ---: | ---: | ---: | ---: | ---: | ---: | ---: |
| Original | 26.954–63.404 | 1,716 | 47.08 | 20.57 | 19.80 | 11.88 | 1.49 |
| Seven copies, manual masks | 26.971–63.382 | 1,729 | 47.48 | 20.33 | 20.03 | 11.74 | 1.43 |
| Seven copies, derived masks | 27.002–63.445 | 1,728 | 47.41 | 20.32 | 19.84 | 11.78 | 1.42 |

These were separate launches at 1020/460.8/1600 MHz with about 707 draws
per frame and zero shader compilations in the measured windows. The small
CPU difference may include run-to-run variation. The final run used the
same compiled D3D8 object as the normal build. See `out/goal720/bind/`
for the log and screenshot and `out/goal720/pscopy/` for the host test.

`D3DDevice_SetPixelShader` now copies 56 method words in seven contiguous
ranges and derives the dirty bits from the same ranges. Texture modes
still go through `SetComplex`. Each bind restores constants even when the
shader handle stays the same. The linked AArch64 function shrank from
2,260 to 2,040 bytes. A host test compared the old and new copies on
10,000 randomized inputs and found identical method words and dirty
bits, including bits already set before the call.

## Renderer before the binding change

The matched 26–50 second windows show **43.41 → 47.18 FPS**. The longer
verification held **47.08 FPS**. It needs about 3.91 ms less game CPU time
and 3.13 ms less GPU time to reach 60 FPS. Both builds kept 4× filtering.

| Version | Frames | Draws/frame | FPS | GPU ms | Game CPU ms | Render CPU ms | Capture ms |
| --- | ---: | ---: | ---: | ---: | ---: | ---: | ---: |
| Baseline | 963 | 707.3 | 43.41 | 22.92 | 20.32 | 11.55 | 1.46 |
| All shader changes | 1,049 | 707.6 | 47.18 | 19.69 | 20.58 | 11.89 | 1.49 |
| All changes, extended to 65 s | 1,716 | 707.3 | 47.08 | 19.80 | 20.57 | 11.88 | 1.49 |

The last row includes the second. Its complete reporting intervals span
26.954–63.404 seconds. Of 1,716 frames, 1,710 took longer than 17.5 ms.
Game CPU utilization was 96.85% of one core. Average waits for the render
thread and GPU were 0.03 and 0.05 ms respectively. The three expensive
draws averaged 3.59 ms on five sampled frames.

The hardware run used the scripted launcher, a dedicated log port and
the existing version 7 cache folder with source-hashed entries. The
normal build at that point used generator version 8. Both linked the standard game
partitions, render thread and final shader generator. The launcher's
only renderer change was the cache folder. No CPU experiments or timed
switches were active. The temporary NRO was removed after a SHA-256
check. The installed game was left in place.

The current build at `out/goal720/normal/chaostheory.nro` includes the
binding change and defaults to dynamic resolution. Use `CT_DYN_RES=1` for the
fixed 720p test. See `out/goal720/verified.json` for the measured windows
and `out/goal720/check720/` for the game log and screenshot.

## Isolating code placement

Relinking the verification objects with only a different function order
gave **47.72 FPS** over 1,061 frames at 26.958–49.188 seconds. Game CPU
fell from 20.58 to 20.17 ms against the matched window. Render CPU was
11.52 ms, GPU time 19.79 ms and capture 1.46 ms. The top 100 guest
functions by self samples occupied 77 distinct 4 KiB pages by symbol
range, down from 104. This count includes entire functions, including
untaken branches. It does not measure instruction cache misses.

The order was generated from the existing Lighthouse profile in
`out/nxlink/profile/`. The linker script puts the Switch startup code
first, then groups guest code by self samples and sampled call adjacency.
No call fusion or prefetch changes were used in this test. The improvement
is small and comes from one pair of runs, so the normal linker order
remains the default. The separate build with ordinary game startup is
`out/goal720/ordered/chaostheory.nro`. See `out/goal720/ordering-check.json`
and `out/goal720/orderonly/{order.py,order.ld,placement.log}`.

## Same-launch comparison of combiner and projection changes

The first two changes improved **43.03 to 46.99 FPS** at 4× filtering.
The GPU saved 2.41 ms per frame. The game thread did essentially the same
work. This leaves 3.99 ms to recover on the GPU and 3.72 ms on the game
thread for 60 FPS in this view.

| Renderer | Frames | Draws/frame | FPS | GPU ms | Game CPU ms | Render CPU ms | Capture ms |
| --- | ---: | ---: | ---: | ---: | ---: | ---: | ---: |
| Original | 610 | 708.5 | 43.03 | 23.07 | 20.35 | 11.57 | 1.42 |
| Both shader changes | 1,522 | 708.4 | 46.99 | 20.66 | 20.39 | 11.62 | 1.41 |
| Both changes with light barriers | 478 | 708.2 | 47.45 | 19.95 | 20.36 | 11.64 | 1.41 |

The test binary contained both generators. It alternated between them
without changing the camera, filtering, clocks or game code. The original
ran at 41.21–43.24, 45.26–49.31 and 65.48–73.57 seconds. The optimized
generator ran at 27.03–37.17, 53.33–61.43, 77.61–85.71 and 103.86–109.92
seconds. Exclude transition intervals, a report containing three shader
creations and the screenshot after 111 seconds. The additional light
barrier test ran at 89.76–99.84 seconds. Keep that setting experimental
pending coverage of feedback, shadows and vision modes.

Local evidence is in `out/goal720/combined/mission.log`,
`out/goal720/combined/alternating.json` and `out/goal720/combined/t111.jpg`.
The normal build contains no timed shader switches.

## Run conditions

* Handheld clocks of 1020 MHz CPU, 460.8 MHz GPU and 1600 MHz memory.
* `CT_DYN_RES=1` pins both the internal scene and display to 1280×720.
  Leave the opening camera still, with the mission HUD visible.
* `CT_PROF=0 CT_CPU_DIAG=1 CT_PERF_DIAG=1`. No shader or draw skips.
  FPS is total frames divided by elapsed time. The times below are per
  frame, weighted by frames over whole reporting intervals. Capture is
  already included in game CPU time.
* The baseline went through the normal menu. Subsequent test builds used
  the same mission launch data and scripted prompts. Wait for the opening
  autosave and shader compilation to finish before timing.

## Individual changes

The requested window was 26–50 seconds after the mission process started.
All included intervals had 1280×720 resolution and zero shader compilations.
All three runs used the renderer's default 4× filtering override.

| Test | Frames | Draws/frame | FPS | GPU ms | Game CPU ms | Render CPU ms | Capture ms |
| --- | ---: | ---: | ---: | ---: | ---: | ---: | ---: |
| Baseline | 963 | 707.3 | 43.41 | 22.92 | 20.32 | 11.55 | 1.46 |
| Out-of-line indirect calls and omitted frame pointers in hot partitions | 931 | 707.5 | 41.91 | 23.70 | 20.24 | 11.68 | 1.42 |
| Remove projected divides for constant W | 998 | 709.7 | 44.96 | 22.04 | 19.89 | 11.60 | 1.44 |

These are single runs. The CPU experiment left the GPU code unchanged
and still differed by 0.78 ms of GPU time. Small changes need a repeat.
The experimental call dispatch changes are absent from the normal build.

## Texture filtering

The combiner changes alone averaged **45.52 FPS** over 1,010 frames in
the same 26–50 s window. Game CPU took 20.41 ms and GPU time was 21.74 ms.
This build then changed filtering within that same launch. The table excludes
the transition intervals and the screenshot captures.

| Filtering override | Mission seconds | Frames | FPS | GPU ms | Game CPU ms |
| --- | ---: | ---: | ---: | ---: | ---: |
| 4× | 27.65–45.81 | 828 | 45.58 | 21.70 | 20.42 |
| Game setting | 53.88–61.94 | 365 | 45.26 | 21.91 | 20.42 |
| 2× | 68.02–76.08 | 371 | 45.98 | 21.54 | 20.36 |
| 4× again | 84.17–96.32 | 551 | 45.38 | 21.79 | 20.38 |

Reducing filtering gave no consistent improvement. Keep the 4× default.

## Recompilation and texture experiments

The next test kept 4× filtering and combined three CPU experiments. The
first fused 100 profile-selected caller/callee pairs across 16 partitions.
The second used the sampled call graph to group guest functions at link time.
The top 100 functions by self samples occupied 82 distinct 4 KiB pages by
linked symbol range, down from 110 in the fused build. The third prefetched
bound headers and resource table entries and separated table collisions
from the first lookup, following Crimson Skies. It also specialized copies
of full state pieces. All three are local experiments.

The same build then switched on the texture optimizations for one interval
and back off for a repeat. These are warmed windows at fixed 1280×720.

| CPU experiment | Seconds | Frames | FPS | GPU ms | Game CPU ms | Render CPU ms | Capture ms |
| --- | ---: | ---: | ---: | ---: | ---: | ---: | ---: |
| Before texture changes | 26.77–44.92 | 861 | 47.43 | 20.63 | 19.91 | 11.95 | 1.42 |
| Texture changes enabled | 57.84–71.98 | 685 | 48.44 | 19.81 | 19.89 | 12.09 | 1.42 |
| Texture changes disabled | 76.02–84.12 | 386 | 47.64 | 20.55 | 19.92 | 11.97 | 1.42 |

The texture changes saved 0.80 ms of GPU time against the pooled off
windows. There is no measurable capture improvement. The difference in
game CPU between launches is small and cannot be attributed to one of the
three changes. The normal build keeps the original game code and capture.

The test binary isolated the three expensive draws after 86.38 s by
temporarily omitting them. All timing windows above end before this
diagnostic. The two captures were taken at different animation times, so
they cannot prove that the draws are redundant. All draws remain enabled
in the normal build. Local data is under `out/goal720/tex/`.

## Measuring overdraw in the three blended draws

The four vertices per draw seen at mission startup were misleading.
During gameplay the three draws with key `E14AF2BC3922D554` each used
40 vertices in all 19 sampled frames after 26 seconds. GPU counters
around each draw showed **5.29 million shaded fragments per frame**,
equivalent to 5.74 passes over the 1280×720 screen. These counts include
overlapping fragments. They do not measure unique pixels or visible
contribution after blending.

| Draw in order | Mean samples passed | Mean fragment invocations | Mean GPU ms |
| --- | ---: | ---: | ---: |
| First | 841,245 | 841,245 | 0.649 |
| Second | 1,672,922 | 1,672,922 | 1.249 |
| Third | 2,772,661 | 2,772,661 | 2.056 |

Combined GPU time ranged from 3.12 to 4.76 ms and averaged 3.95 ms.
Both full-screen reference draws gave exactly 921,600 samples and
invocations each. The diagnostic surrounded geometry submission with
timestamps and read counter differences after the frame fence. No draws
were omitted. This measures the instrumented run, with possible timing
effects from the queries. See `out/goal720/coverage/` for the log,
instrumentation and `counts.json`.

A second launch tested an early return when the first texture or vertex
color had zero RGB. The variant still wrote alpha and allowed stencil
operations. It calculated derivatives before branching and used
`textureGrad` for the two remaining lookups. Its UAM binary grew from
1,024 to 3,072 bytes. The entire change regressed both test intervals.
The experiment does not isolate the cost of the branch from the cost of
explicit gradients.

| Shader | Frames | FPS | GPU ms/frame | Frames with counter samples | GPU ms per million fragments in the three draws |
| --- | ---: | ---: | ---: | ---: | ---: |
| Original | 1,542 | 47.69 | 19.47 | 20 | 0.750 |
| Early return | 752 | 30.94 | 32.22 | 10 | 2.979 |

Original intervals were 26.953–37.071, 57.270–69.388 and 89.638–99.730 s.
The variant ran at 41.116–53.232 and 73.429–85.617 s. All included
intervals were at 1280×720 with no shader creation. Counter samples use
the windows in `out/goal720/zero/paired.py` and normalize by fragment
count because coverage varies with animation. The suspended first launch
is excluded. The normal shader remains unchanged.

## What contributes to the blended draws

Across 126 sampled draws with 40 vertices each, all ten consecutive
four-vertex groups in each draw had constant vertex color within the
group. None had zero RGB. The base level of the 128×128 BC1 texture in
stage 0 contained 9,227 black texels out of 16,384 and zero transparent
texels. This is a count of decoded block endpoints and selectors, not a
measure of how often filtering returns black on screen. Skipping entire
groups on the basis of vertex color or texture alpha is unsupported.

The 64×64 lighting cube has one mip level. The center texels of both Z
faces have a blue channel of 255, where a conventional normalized
direction would have opposite signs in Z. Direct normalization of the
texture coordinate therefore changes the lighting. A diagnostic using
that substitution measured 0.701 ms per million fragments compared with
0.749 for the original. The overall GPU averages were 19.64 and 19.67 ms
respectively, with different coverage across animation frames. The
normal renderer keeps the cube lookup. See `out/goal720/cube/`.

The next test kept the cube lookup and used `allInvocationsARB` to skip
the two lighting texture reads only when every active lane sampled black
RGB from stage 0. The shader still wrote the calculated alpha and kept
stencil operations. Over 20 original and 13 variant counter samples, the
three draws cost 0.749 and 0.797 ms per million fragments respectively.
The variant was about 6% more expensive per fragment.

The same launch measured 47.74 FPS over 1,546 original frames and
47.54 FPS over 1,153 variant frames. The original windows were
27.027–37.168, 57.395–69.522 and 89.705–99.819 s. The variant windows
were 41.204–53.349 and 73.566–85.677 s. All windows were at 1280×720
with zero shader creations. Scene coverage varied between windows.
The renderer keeps the original shader. See `out/goal720/vote/`.

## Forced early depth and stencil tests

The Lite ran one 105-second Lighthouse trial with two intervals of
`layout(early_fragment_tests) in` for eligible fragment shaders. The
test excluded alpha testing, explicit discards in main and fragment depth
writes. The three draws using key `E14AF2BC3922D554` used the new variant
`F336EF066D9EA055` in both intervals. A trace of the first two frames
with these draws showed stencil writes on pass, with depth writes off.
Skipping them could also change subsequent draws through stencil state.

| Mode | Frames | FPS | GPU ms | Game CPU ms | Draws/frame |
| --- | ---: | ---: | ---: | ---: | ---: |
| Normal | 1,145 | 47.27 | 19.79 | 20.35 | 707.1 |
| Forced early | 857 | 46.96 | 19.82 | 20.41 | 708.0 |

The normal windows were 28.944–37.017, 64.985–75.082 and 97.337–103.387
seconds. The early windows were 52.882–60.934 and 79.112–89.249 seconds.
These exclude transitions, captures, shader creation and reported compile
time. Both modes used 1280×720 and 4× filtering throughout. There was no
measurable GPU saving. The normal renderer keeps automatic test scheduling.
Local results are in `out/goal720/early/alternating.json` and `mission.log`
in the same directory.

## Shader checks

Three indexed draws per frame share the original pixel shader label
`9FA681B5B6494728`. They sample two 128×128 2D textures and a 64×64
cube. The vertex program leaves W at 1 for both 2D coordinate sets.
The renderer now remembers which W components a vertex program can write.
It specializes plain projected 2D samples when W stays 1. A key change
also changes the label in the GPU timing log.

The combiner generator checks downstream uses before replacing a signed
clamp with saturation. It keeps signs for signed reads, V1+R0, the mux
selector and implicit fog. It tracks RGB and alpha separately so an RGB
write cannot incorrectly remove a later alpha clamp.

For ordinary 2D textures with normalized coordinates the generator can
omit a multiply by one and an add of zero. It preserves the half-texel
offset for targets and the glow alignment correction. Plain BC1–3 and
RGBA/BGRA UNORM fetches provide values in [0,1] until a stage overwrites
them. Wide filters use the same flag bits for their tap count, so they
explicitly opt out of both optimizations.

Run the host checks with the same SDK runtime headers as the port.

```sh
g++ -std=c++20 -O2 -I"$SDK/runtime" -Iswitch/deko3d \
  switch/tools/test_combiner.cpp switch/deko3d/nv2a_glsl.cpp -o /tmp/ct-combiner
/tmp/ct-combiner /tmp/ct-light.frag
"$DEVKITPRO/tools/bin/uam" -s frag -r /tmp/ct-light.raw -o /tmp/ct-light.dksh /tmp/ct-light.frag
```

For the traced shader the host UAM emitted 1,088 bytes originally, 1,024
with constant W alone, 768 with combiner simplification alone, 704 with
both and 576 with the additional texture changes. This measures generated
code size. The console uses its own UAM build.

A separate NVIDIA OpenGL compute check compared the original and revised
combiner expressions across 2,048 randomized programs and 2,048 inputs each.
1,008 component values differed across 13 programs, all by less than
0.00001. Repeating the check with normalized 2D and cube inputs and the
texture range optimizations enabled gave 1,081 differing components in
14 programs, also all below 0.00001. These checks cover combiner arithmetic,
excluding texture sampling and rasterization. The local test harness and
logs are under `out/goal720/`.

## Following the game thread

The earlier 8,648-sample hardware profile has 988 sampled adjacencies from
`00273E2F` to `0027363C`. Ghidra shows the upstream `001C53EE` choosing a
virtual method at offset 0xCC or 0xA8. The observed path goes through
`0027416E` and `00273E2F`. Inside `0027363C`, 556 samples also include
`00272A2C` as its immediate child. These inclusive samples overlap and
include descendants. They give no count of calls per frame.

The inner traversal in `002712AD` selects textures and pixel shaders and
sets constants via `00424480`, `0042EF90`, `0042F190` and `00427C00`
(see `config/sc3.toml`). A repeated selection of a shader can restore
constants changed since the previous selection. A handle match alone
cannot justify skipping the call. The extra read-only Ghidra exports are
under `out/goal720/ghidra/` alongside the original profile in
`out/nxlink/profile/`.

## Recompiled integer conversion

Ghidra's `003545b0.c` and the generated guest function show the x87
conversion followed by a residual correction. Of 123 self samples in
this helper, 38 came from `001290A1` and 27 from `001D2626`. The candidate
in `out/goal720/ftol/` reuses the already rounded double for the residual
and handles negative zero and invalid conversions explicitly. The AArch64
build removes the integer-to-double conversion and reduces the helper
from 412 to 372 bytes in the linked benchmark.

On both the host and AArch64 under QEMU, one million cases matched
the translated guest function in partition 89 across the whole register
context and test stack. Cases included all four rounding modes, precision
settings, signed zero, infinities, NaNs, boundary values and random
double bit patterns. On the Lite, the standalone helper measured 47.26 FPS,
20.43 ms game CPU and 19.84 ms GPU in 1,718 frames at 27.121–63.476 s.
The comparison build measured 47.41 FPS, 20.32 ms and 19.84 ms. Both
averaged 707.16 draws per frame. There is no clear benefit from changing
the helper alone. The normal build retains its original implementation.

Ghidra exports under `out/goal720/ftol/ghidra/` show 36 conversion sites
in `001290A1` and nine in `001D2626`. The latter packs three vectors into
words at offsets 0x1C, 0x14 and 0x18. The guest code multiplies each
component by 127.5 and adds 128 before converting. A separate experiment
uses the guest precision mode for both operations, truncates in-range
values and runs the final conversion to reproduce the scratch memory,
registers and popped x87 slots. It falls back for possible memory overlap,
out-of-range values and a final value below one, where earlier scratch
writes can survive.

The host and AArch64 QEMU checks each matched the recompiled caller and
its original conversion helper in 200,000 cases. The tests compared
registers and scratch, input and output memory, including aliases. The
standalone native override was rejected at startup because callers rely
on the recompiler's summary of this function. The measured experiment
recompiled partition `hot.3` with an optional path inside the guest
function. Both modes use the same entry point, with the original body
available on fallback. Of the first 5,000 calls counted on the Lite,
4,860 took the grouped path.

| Same launch, 1280×720 | Frames | FPS | Game CPU ms | GPU ms | Frames over 17.5 ms |
| --- | ---: | ---: | ---: | ---: | ---: |
| Original packing | 1,562 | 48.21 | 19.95 | 19.68 | 1,557 |
| Grouped packing | 1,178 | 48.46 | 19.89 | 19.71 | 1,175 |

Original intervals were 27.055–37.179, 57.383–69.505 and 89.753–99.901 s.
Grouped intervals were 41.225–53.351 and 73.536–85.718 s. The difference
of 0.056 ms on the game thread is small against variation within the
launch. The grouped version remains experimental. See
`out/goal720/pack/alternating.json` and `out/goal720/pack/mission.log`.
Even with grouping, the game thread and GPU would need to save 3.22 ms
and 3.05 ms respectively to average 16.67 ms, with more headroom needed
to sustain that rate through slow frames.

## Resource header capture and feasibility

A single Lite launch alternated original, single pass, NEON, original,
NEON, single pass and original. All retained windows ran at 1280×720
with zero shader compilations and about 707 draws per frame. Clock
readback was 1020/460.8/1600 MHz. See the individual windows in
`out/goal720/headers/alternating.json` and the matching `mission.log`.

| Header capture | Frames | FPS | Game CPU ms | GPU ms | Capture ms |
| --- | ---: | ---: | ---: | ---: | ---: |
| Original | 1,350 | 47.62 | 20.27 | 19.85 | 1.416 |
| Single pass | 767 | 47.56 | 20.29 | 19.81 | 1.414 |
| NEON | 967 | 47.88 | 20.20 | 19.69 | 1.384 |

NEON reduced capture time by 0.032 ms. The second NEON interval and the
preceding original interval both averaged 47.69 FPS. Both variants remain
experimental. In the original windows, 1,346 of 1,350 frames exceeded
17.5 ms. Even eliminating capture entirely would leave the game thread
above 18 ms. At 60 FPS the original path needs to save at least 3.61 ms
of game CPU and 3.19 ms of GPU time on average, with additional headroom
for variation. These are concurrent budgets for the Lighthouse opening.

## Smaller translated functions on the Lite

The experiment rebuilt all 14 hot partitions with Clang `-Os` in place
of `-O2`. It retained frame pointers and the same guest synchronization,
dispatch, game code and shaders. The linked ELF comparison covers 1,335
weak guest entries in those partitions, excluding native overrides.
These entries account for 4,984 self samples in the earlier OLED profile.

| Compiler | Instructions | SP/FP loads and stores | Other loads and stores | BL and BLR |
| --- | ---: | ---: | ---: | ---: |
| O2 | 450,013 | 16,013 | 184,699 | 9,751 |
| Os | 433,216 | 16,085 | 177,368 | 9,761 |

These are static counts. Other memory operations include guest memory
and context accesses. The counts cannot establish a reduction in dynamic
register synchronization. See `out/goal720/small/size.py` and `size.log`.

| Lite build | Seconds | Frames | FPS | Game CPU ms | GPU ms | Frames over 17.5 ms |
| --- | ---: | ---: | ---: | ---: | ---: | ---: |
| O2 | 27.002–63.445 | 1,728 | 47.41 | 20.32 | 19.84 | 1,723 |
| Os hot partitions | 27.725–64.109 | 1,741 | 47.85 | 20.15 | 19.79 | 1,735 |

Both launches used fixed 1280×720, 4× filtering, 1020/460.8/1600 MHz,
about 707 draws per frame and zero shader compilations in the windows.
See `out/goal720/verify-small.py` and `out/goal720/small-check.json`.
The game thread difference of 0.16 ms falls within the variation seen
across launches and code layouts. Keep O2 as the default. The smaller
build still needs to save 3.49 ms of game CPU and 3.12 ms of GPU time
per frame on average to reach 60 FPS in the opening view.

## Full-screen shader variants

The Lite alternated the normal renderer, extended normalized texture
handling and explicit level-zero sampling in one 1280×720 launch. The
first variant included BGRA8 render targets and geometry-shader quads
in the normalized texture checks, retaining target offsets and W division
on quads. The second used GLSL `textureLod` for eligible single-level
2D and cube textures with matching point or linear filters, excluding
anisotropic overrides, shadow comparisons and wide taps.

| Texture variant | Frames | FPS | Game CPU ms | GPU ms |
| --- | ---: | ---: | ---: | ---: |
| Original | 1,344 | 47.55 | 20.33 | 19.82 |
| Extended normalized textures | 768 | 47.61 | 20.34 | 19.89 |
| Explicit level zero | 960 | 47.57 | 20.28 | 19.96 |

Neither variant reduced average GPU time across the warmed intervals.
The two full-screen draws changed shader keys in both variants. In the
normalized variant one measured 0.89 ms versus 0.94 ms, the other 1.12 ms
in both modes. These shader averages cover only two variant samples
and four baseline samples. The expensive group of three blended draws
retained its original key in every mode. Both experiments remain outside
the normal build. See `out/goal720/level/alternating.json` and `groups.py`.

## Saturation in the lighting product

The original lighting shader computes the componentwise expression
`sat(d * v + clamp(c * v, -1, 1))`. The draw constant c comes from
an unsigned color byte and d is a saturated dot product. Replacing the
inner clamp with saturation is equivalent for finite v here. If v is
nonnegative, both inner clamps agree. If v is negative, both terms in
the sum are nonpositive with either clamp and the outer saturation
returns zero. This argument depends on how this shader uses the product.
It does not apply to arbitrary signed combiner outputs.

The local harness in `out/goal720/product/proof.cpp` compared both fused
and separate multiply-adds over 9,980,228 finite random inputs. All
matched. UAM reduced the raw program from 576 to 512 bytes. The Lite
experiment required an exact generated source match before changing
that single expression and retained the original texture reads, alpha,
blending and stencil behavior.

| Lighting shader | Counter frames | Fragments/frame in three draws | ms/million fragments | All timed frames | GPU ms | FPS |
| --- | ---: | ---: | ---: | ---: | ---: | ---: |
| Original | 20 | 5,030,316 | 0.7483 | 1,544 | 19.64 | 47.69 |
| Saturated product | 13 | 5,277,383 | 0.6826 | 1,156 | 19.49 | 47.64 |

Cost per million fragments fell 8.8%, equivalent to 0.33 ms at five
million fragments. The animation covered more pixels in the variant
samples. Overall game CPU measured 20.23 and 20.29 ms respectively.
The game thread still limits frame rate. See `out/goal720/product/`
for the alternating windows, shader sources and `paired.py` counters.

The production generator recognizes the four RGB operations, checks that
the sum is saturated and rules out alpha reads of the product's blue
channel, including V1R0_SUM. The first verification missed the live
shader because the fixture encoded two unused alpha operands differently.
The corrected fixture uses 0xD4D81010 and the guard checks actual blue
reads. The new host tests also cover negative inputs, simultaneous alpha
reads, a changed sign, surviving R0 and signed R1. Cache version 9 is used
for normal builds.

The second Lite verification logged `lighting720 match=1` for the
generated source. Its generator object was byte-identical to the one
linked into `out/goal720/normal/chaostheory.nro`. The verification used
the scripted Lighthouse start, source-hashed version 7 cache folder and
a source comparison at compile time. It had no timed shader switches.

At native 1280×720 and 4× filtering, the corrected build averaged
47.21 FPS, 20.23 ms game CPU and 19.53 ms GPU across 1,720 frames
at 26.929–63.362 seconds. There were zero shader compilations and
1,715 frames above 17.5 ms. The missed match in the previous launch
measured 47.52 FPS, 20.27 ms game CPU and 19.97 ms GPU. The isolated
shader improvement has not yielded a repeatable frame-rate gain.
See `out/goal720/lightfinal-check.json` and `lightfinal/mission.log`.

## Game thread after the lighting change

The grey Lite ran the same verification NRO with sampling at 800 Hz and
96 stack frames. Subtract the cumulative thread 14 snapshots at 33.073
and 66.866 s. The first export suspended sampling until 46.818 s. The
remaining **15,233 samples** across **4,840 paths** reconcile exactly
with the PC total, self counts and inclusive counts. There were no dropped
paths, new depth caps or pause, context or resume failures. The two
ten-second intervals reported 759 and 764 effective Hz. The 854 complete
frames at 47.391–65.508 s averaged 20.46 ms game CPU, 11.86 ms render
CPU and 19.54 ms GPU, including profiler overhead. GPU wait averaged
0.008 ms and only four stacks contained WaitGpuFrame.

| Sampled path | Inclusive samples | Share | Self samples |
| --- | ---: | ---: | ---: |
| Scene rendering 00236EEB | 9,505 | 62.40% | 20 |
| Object dispatch 0020E9A3 | 5,535 | 36.34% | 159 |
| Level tick 001F80D5 | 4,165 | 27.34% | 117 |
| Static mesh 0019D5D1 | 3,154 | 20.71% | 235 |
| Draw submission 0042F500 | 1,296 | 8.51% | 44 |
| Threaded::Draw | 990 | 6.50% | 62 |
| Threaded::SendState | 792 | 5.20% | 379 |
| Dirty state flush 00264604 | 511 | 3.35% | 244 |

Inclusive paths overlap. Of the 1,711 samples through 00269BD9, 1,194
continued directly to 0042F500 and 488 to 00264604. Within 0042F500
the immediate children included Threaded::Draw (977), SyncDeferred
(157) and mutex lock/unlock (73). Ghidra shows 00264604 walking linked
lists and testing cached state before dispatching changes. Preserving
inline title writes and per-call lock semantics matters when combining
these paths. Of 300 memcpy leaf samples, 107 had Threaded::Draw as
their immediate caller. The 115 samples in svcWaitProcessWideKeyAtomic
came through kernel::Wait, so attributing all lock costs to D3D would
overstate its share.

DWARF-based ARM64 attribution found 4,555 samples accessing guest
memory (29.90%), 2,123 accessing guest register context (13.94%),
762 accessing host stack (5.00%) and 1,115 unresolved generated
memory accesses (7.32%). Context samples split into 609 at entry,
740 at direct calls, 303 at indirect calls, 7 at tail calls, 406 at
return and 58 elsewhere. Of 1,488 directly identified GPR accesses,
696 included ESP. The largest single function and region combination
had 40 context samples. The main opportunity spans many call sites.
These wall-time samples measure neither dynamic call counts nor
recoverable CPU time.

Artifacts under `out/goal720/liteprof/` include the matching ELF,
`mission.log`, `flamegraph.svg`, `functions.csv`, `translation.md`,
`parents.txt` and `children.txt`. Run `precompute.py` with
`PYTHONPATH=switch/tools:out/analysis-python` and then `bash report.sh`
from the repository root using the scripts in that directory.

With sampling and per-shader diagnostics off, the same NRO measured
47.70 FPS over 1,732 frames at 27.080–63.393 s. Every frame exceeded
17.5 ms. Game CPU averaged 20.27 ms, GPU 19.38 ms and render CPU
11.65 ms. There were zero shader compilations and the live lighting
source matched. See `out/goal720/quiet-check.json`. The Lite returned
to the loader and the temporary NRO was removed after hash verification.

## Passing ESP through ARM registers

A private translated entry takes guest ESP as a third argument and
returns the updated ESP. The caller still saves the original guest state
before the call. The callee still commits updates to the context and
returns the actual resulting ESP, including after any nested calls.
This avoids assuming a fixed guest stack delta or keeping the old ESP
live in a host register across the call. Existing guest entry points
remain available as two-instruction wrappers. Native replacements
retain their original interface. Indirect calls still use the standard
entry points.

The experiment rebuilt the 14 hot partitions. It changed 3,171 direct
call sites at 3,112 distinct guest addresses, targeting 742 functions.
All 742 public symbols were checked against weak aliases in both linked
ELFs. The baseline Lite profile included 76 sampled loads covering ESP
in the selected direct call regions and 151 at the selected entries.
Some entry samples may be from callers still using the public interface.
A paired load can also carry other state. These counts describe the
scope of the experiment, not guaranteed savings.

| Linked hot bodies | Instructions | SP/FP memory ops | Other memory ops |
| --- | ---: | ---: | ---: |
| Standard | 450,013 | 16,013 | 184,699 |
| ESP argument and result | 449,210 | 15,918 | 183,238 |

The counts cover the same 1,335 translated functions. The second row
excludes 5,936 bytes of entry wrappers, so total text for these symbols
grew by 2,724 bytes. In 00051CF6, both calls to 0004D56A use the new
entry. The caller shrank from 303 to 295 instructions and from 26 to
25 explicit host stack operations. The 28-instruction callee takes ESP
in W2 and returns the incremented value in W0.

| Lite at 1280×720 | Seconds | Frames | FPS | Game CPU ms | GPU ms | Render CPU ms |
| --- | ---: | ---: | ---: | ---: | ---: | ---: |
| Standard | 27.080–63.393 | 1,732 | 47.70 | 20.27 | 19.38 | 11.65 |
| ESP argument and result | 26.750–63.066 | 1,754 | 48.30 | 19.98 | 19.36 | 11.65 |

Both launches averaged 706.7 draws with 4× filtering and zero shader
compilations in the retained intervals. The game CPU difference was
0.285 ms. The candidate still exceeded 17.5 ms on 1,752 frames. The
two launches used different code layouts. A matched comparison and
guest-state differential checks are needed before adopting the change.
The standard build remains unchanged. See `out/goal720/regpass/` for
`gen.py`, `measure.py`, `size.py`, disassemblies and the mission log.
The timing comparison is in `out/goal720/regpass-check.json`.

## Same-launch ESP comparison

The follow-up NRO embeds both sets of translated functions. A public
wrapper reads a relaxed atomic selector. The selected direct calls link
to private functions within the chosen version, including nested calls.
The control also uses private entries so neither version incurs a
selector read on those edges. Both share the original per-site indirect
call caches. The two sets of functions occupy different addresses and
the wrappers have a cost, so this test cannot fully isolate code layout.

A source check reversed the calling convention changes and compared
1,026 paired function bodies covering all 3,171 modified sites. A separate
test ran 00051CF6 and its four translated callees 0004D56A, 0004FCBE,
0004F743 and 0004F660. The five-function chain used the actual Clang
objects from the Lite build under QEMU. All 20,000 randomized cases
matched on the full guest context, returned stack pointer and scratch
and input memory. The same test passed with host GCC and devkitA64 GCC.
The harness supplies synthetic plane and vertex data and clears DF for
forward MOVSD copies. Randomizing DF initially made the control copy
backwards over its saved registers. The checks cover this chain with
DF clear and do not establish equivalence for all translated functions.

| Lite at 1280×720 | Frames | FPS | Game CPU ms | GPU ms | Render CPU ms |
| --- | ---: | ---: | ---: | ---: | ---: |
| Standard calling convention | 1,515 | 46.91 | 20.705 | 19.477 | 11.588 |
| ESP argument and result | 1,158 | 47.68 | 20.275 | 19.411 | 11.599 |

The three control intervals measured 20.737, 20.709 and 20.668 ms of
game CPU, compared with 20.269 and 20.280 ms in the two interleaved
register intervals. All retained windows had zero shader compilations
and about 707 draws per frame. The direction agrees with the separate
launches. The 0.430 ms difference applies to this paired build. The
absolute control cost is higher than in the standalone run, and the
private versions still have different layouts. The normal NRO keeps
the standard convention pending broader validation. See
`out/goal720/regpair/{gen.py,verify.py,linked.sh,alternating.json,mission.log}`.

## Building the ESP experiment

The native Switch build accepts `PASS_ESP=1`. The default remains off.
Use an SDK that generates hot partitions with direct calls and weak
aliases. For a fresh SC3 translation, add the following line under
`[xbe]` in `config/sc3.toml` before running `switch/recomp.sh`.

```toml
hot_functions = "sc3-hot.txt"
```

[The address list](../config/sc3-hot.txt) preserves the order of the
1,344 functions in the 14 measured hot partitions. Other SDK versions
or configuration options may change their partitioning and eligibility.
With the usual native build dependencies and environment, run

```sh
python3 switch/tools/test_pass_esp.py
PASS_ESP=1 bash switch/build.sh -i sc3 -o out/esp-sc3
```

The build links the unmodified objects first. The experimental transform
requires a matching weak alias and a recognized prologue and call sequence.
It creates private sources and objects under `esp-*` in the output directory,
retains normal object order and checks the public aliases again before
packaging. The per-callee site counts are in `esp_calls.json`.
Use the ELF from the same build for profiling. The private symbols have
a `reg_sub_` prefix.

With the existing benchmark generation in `out/nxlink/gen`, all 14
rewritten sources and all 14 ARM64 objects after debug stripping matched
the standalone hardware experiment byte for byte. Repeat builds produced
identical NRO hashes. Disabling the option restored the original NRO
hash. The optional normal-start build is in `out/goal720/espcheck/`.
It uses the usual dynamic resolution default. The fixed 720p tests used
a separate scripted launcher.

A diagnostic build checked ESP against the context at private entry
and after direct calls. By 70.209 s the Lite had returned through
2,094 of 3,171 instrumented sites across startup and Lighthouse with
zero reported mismatches. This leaves 1,077 sites uncovered and does
not verify the rest of the register file. See
`out/goal720/espverify/mission.log`. Diagnostic timings are excluded.

## ECX input and EAX output on direct calls

Three additional builds use the same private entries as the ESP test.
The ECX version passes the caller's ECX local at 2,536 sites where
the caller already commits it. At another 448 sites the argument is
read from the current context. In total 690 functions receive ECX.
The EAX version returns ESP and EAX as two 64-bit fields, placing each
in a separate ARM64 return register. It changes 702 callees and 2,916
caller reloads. The combined build uses both changes. All retain
the original context stores and indirect-call interface.

| Variant | Body instructions | SP/FP accesses | Other loads and stores | Public wrapper bytes |
| --- | ---: | ---: | ---: | ---: |
| ESP | 449,210 | 15,918 | 183,238 | 5,936 |
| ESP plus ECX | 450,330 | 15,955 | 183,262 | 8,160 |
| ESP plus EAX | 449,359 | 15,942 | 182,201 | 5,936 |
| ESP plus both | 450,775 | 16,007 | 182,285 | 8,160 |

The body counts cover the same 1,335 linked functions and exclude
the public wrappers. Each variant passed the weak-alias check and
20,000 AArch64 QEMU comparisons of the five-function chain against
the original convention. The tests used each build's compiled objects
and checked returned EAX where applicable. A source comparison reversed
the argument and return changes across all 14 partitions and matched
the ESP-only input. The tests do not cover every game path.

| Direct-call variant | Frames | FPS | Game CPU ms | GPU ms | Render CPU ms | Frames over 17.5 ms |
| --- | ---: | ---: | ---: | ---: | ---: | ---: |
| ESP | 1,754 | 48.30 | 19.98 | 19.36 | 11.65 | 1,752 |
| ESP plus ECX | 1,768 | 48.71 | 19.89 | 19.33 | 11.84 | 1,768 |
| ESP plus EAX | 1,765 | 48.59 | 19.86 | 19.35 | 11.53 | 1,764 |
| ESP plus both | 1,764 | 48.60 | 19.88 | 19.58 | 11.58 | 1,763 |

Each row covers complete reporting intervals between 26 and 65 seconds
in a separate Lighthouse launch at fixed 1280×720, 4× anisotropy and
1020/460.8/1600 MHz. No shaders compiled in these windows. The interrupted
ECX run was excluded and repeated. See `out/goal720/regax-check.json`
and the logs in `regpass`, `regcx`, `regax` and `regmore` respectively.
The CPU differences of 0.10–0.13 ms may include launch variation.
Combining the changes showed no further benefit. ECX and EAX remain
experiments outside the build.

## Feasibility at 60 FPS

The fastest run averaged 20.53 ms per frame. Sustaining 60 FPS requires
cutting 3.86 ms from that interval. The game thread and GPU overlap.
The game thread must save at least 3.22 ms (16.2%) and the GPU at
least 2.66 ms (13.8%) to bring their averages within 16.67 ms.
The game thread spent only 0.038 ms waiting for the GPU per frame.
Even with zero GPU wait, the measured game CPU work alone limits this
view to about 50.3 FPS. The GPU alone would limit it to about 51.7 FPS.
These are optimistic estimates at the current workload. They exclude
frame pacing overhead and leave no margin for slower frames or scenes.

## Filtering after the ESP and lighting changes

The identical ESP-only NRO ran at fixed 1280×720 with the game's filtering
(`CT_ANISO=1`). The 1,767 frames from 26.831 to 63.129 s averaged
48.68 FPS, 19.88 ms game CPU and 19.13 ms GPU. All exceeded 17.5 ms.
The 4× run above took 19.36 ms GPU. The 0.23 ms difference across
launches is small, and the earlier within-launch test showed no consistent
advantage. The default stays at 4×. See `out/goal720/nativeaf-check.json`.

## Linking lighting draws to guest calls

Two diagnostic builds sampled complete draw sequences between Present
calls. The game thread recorded guest entries and exits, receiver addresses,
selected arguments and Draw calls. The render thread independently counted
Draw calls and tagged shader key `E14AF2BC3922D554` with its draw ordinal,
primitive, start, count and vertex count. The parser checked both draw
totals and the first three draw arguments at the tagged ordinals. These
are work counts only. Logging a frame can stall the game for half a second.

The first run sampled frames 1000 through 2500 at intervals of 300. The
first was still transitioning and had 28 vertices per tagged draw. Each
of the next five had 40. In these five frames at fixed 720p and 4× filtering:

* Each frame had one entry to level tick `001F80D5` and three to scene
  rendering `00236EEB`. Two scene entries were nested in the first.
* Of 699–713 draws, 398–412 came through static mesh `0019D5D1`.
  It ran 216–224 times for 89–91 distinct first stack arguments and
  49–50 distinct ECX receivers. Grouping by receiver, first argument
  and enclosing invocations of `00236EEB`, `00233A87`, `00231030` and
  `0023644D` left only 0–2 repeated visits. These scopes approximate
  passes. Pointer equality cannot establish identical render state.
* Exactly 36 static mesh visits per frame produced no Draw. Ghidra shows
  state changes before section tests, so removing these visits wholesale
  would require a separate check of side effects.
* The two calls to `002712AD` from `00272A2C` ran 62 times each. The
  first issued 88 draws and the second just two. Ghidra shows opposite
  selection flags and a state update after the list traversal, including
  a flag at offset 0x47 on the second call. The second traversal cannot
  simply be dropped.
* All 18 tagged draws across six frames came through `002301A9` from
  `00233E19` at return address `00233F24`, followed by `0020E9A3`.
  Each frame had three distinct object receivers. None of these draws
  ran inside the static mesh path.

The local builds, source probes, logs and reconciliation scripts are in
`out/goal720/visits/` and `out/goal720/owners/`. The latter also contains
read-only Ghidra exports for the object traversal.

The second run matched game and render counts of 697, 715, 707 and 702
draws at frames 1300, 1600, 1900 and 2200. All twelve tagged draws
had 60 indices and 40 vertices. Their instrumented guest ancestors were

```
00233E19 → 002301A9 → 0020E9A3 → 0018DF8A → 001D2881 → 001D2787
```

The return address from the last helper was always `001D307A`. Ghidra
shows that the branch selects `001D2787` or `001D26E3` after testing
material flags. The two helpers use different vertex producers. In the
earlier 15,233-sample profile only 159 game-thread samples (1.04%) were
under `001D2787`, including descendants. The cost of the shaded fragments
and the CPU cost of static meshes require separate optimizations. No
draws were suppressed and the diagnostic hooks stay outside normal builds.

## Batching state copies on the game thread

The raw capture now reserves space once per group of complete 64-byte
pieces selected by a mask. The source and destination sizes are fixed for
these copies. Each retains the original offset and length header. Partial
pieces still use the per-range path to avoid copying unrelated fields.
This applies to constant registers and the ordinary and fixed-function
state ranges. The comparison path, resource headers and locks are unchanged.

The Lite alternated the ESP-only control, batching, batching with unrolled
deferred state comparisons, control, both, batching and control. All seven
intervals were clear of mode switches and shader compilation. The run used
fixed 1280×720, 4× filtering and 1020/460.8/1600 MHz. Local results are
in `out/goal720/bulkpair/alternating.json` and the corresponding mission log.

| Variant | Frames | FPS | Game CPU ms | Capture ms | Render CPU ms | GPU ms |
| --- | ---: | ---: | ---: | ---: | ---: | ---: |
| Control | 1,363 | 48.24 | 20.005 | 1.451 | 11.726 | 19.330 |
| Batching | 882 | 48.53 | 19.949 | 1.388 | 11.719 | 19.494 |
| Batching and unrolling | 879 | 48.43 | 19.923 | 1.385 | 11.723 | 19.579 |

Capture is part of game CPU time. The two batching windows averaged 1.386
and 1.390 ms versus 1.454, 1.450 and 1.448 ms for the controls. The 4.3%
capture saving was consistent. The additional CPU difference from loop
unrolling was smaller than the variation between its two windows. Only
batching was retained. Both earlier standalone combined runs lost the
host log connection, so the table uses the completed alternating run alone.

An AArch64 QEMU test checked the emitted headers and payloads for 20,000
masks, including each single-bit case. Host tests replayed the packets
against a byte-by-byte reference for 20,000 ordinary and fixed-function
masks and 20,000 constant ranges, including partial tails. Local harnesses
are under `out/goal720/bulk/` and `out/goal720/bulkfinal/`.

The separate Lite run with `CT_VERIFY_STATE=1` reported 1,172,097 state
captures and 7,308,907 resource lookups checked by 55.627 s with zero
differences. The checks compare reconstructed state and resource headers,
not the resulting pixels. Timings from this diagnostic are excluded.
The rebuilt `out/goal720/normal/chaostheory.nro` uses the same render
thread object after stripping debug information. It keeps the standard
startup, resolution policy and guest calling convention. The performance
comparison used the scripted fixed 720p build with ESP passing enabled.

## Projected coordinates on full-screen triangles

Version 10 carries the vertex program's unit-W mask through the quad
geometry shader. That shader extends texture coordinates to the pulled
corners with weights summing to one. A component that is one at all
three vertices stays one in exact arithmetic. A projected 2D fetch can
then use XY directly. This also applies to the glow filter with shared
taps. The shader still applies rectangle dimensions, target scale,
half-texel correction and partial-target clamping. The optimization
excludes shadow samples, fixed-function vertex processing, pixel-shader
unstretch and any stage whose vertex program can write W.

One fixed 720p Lite launch alternated control, unit W, unit W plus
texture-size normalization in the CPU constants, control, both, unit W
and control. These warmed intervals had zero shader compilations and
kept 4× filtering and 1020/460.8/1600 MHz. The full-screen column is
the scaled 640×480 guest target without depth, drawn at 1280×720.

| Variant | Frames | FPS | Game CPU ms | GPU ms | Full-screen ms | 256×256 ms |
| --- | ---: | ---: | ---: | ---: | ---: | ---: |
| Control | 1,375 | 48.66 | 19.78 | 19.33 | 2.819 | 1.467 |
| Unit W | 791 | 49.02 | 19.74 | 18.99 | 2.556 | 1.437 |
| Both | 987 | 48.87 | 19.78 | 18.97 | 2.512 | 1.434 |

Full-screen time ranged from 2.80 to 2.84 ms in control intervals and
2.53 to 2.59 ms with unit W. The depth-bound target averaged 13.54 and
13.55 ms respectively. The CPU normalization experiment saved only
0.013 ms more on the GPU overall and remains outside the build. The test
also allowed fixed pretransformed float2 inputs, but sampled quad draws
used vertex programs. The integrated version is limited to vertex programs.
See `out/goal720/qproj/` for the log, `analysis.py` and `targets.py`.

The separate integrated run measured **48.90 FPS** over 1,778 frames
from 26.746 to 63.110 s with no shader compilations. The game thread
took 19.83 ms and the GPU 19.14 ms, including 2.546 ms on the full-screen
target. Of these frames, 1,775 exceeded 17.5 ms. The two full-screen
shader labels were `D49675AF8C1210D4` and `97F61E206EF44F56`.
The four measured target shader labels matched the unit-W experiment.
The test used the normal shader generator object, scripted startup,
ESP passing, fixed 720p and the existing source-hashed cache directory
(g7). The normal NRO keeps its defaults and uses g10. See
`out/goal720/qfinal/mission.log`, `mission.jpg` and `targets.py`.

Host combiner checks passed. UAM compiled shared wide filters for all
eight tap counts with mixed projected and unit-W stages. A float32
simulation of 1,008 representative quad corners found four W values
differing from one after extrapolation, with a maximum error of about
1.2e-7. This checks representative geometry only. The screenshot taken
after the timed window is a visual check, not a pixel-equivalence test.

## Indirect calls on the Lighthouse game thread

A diagnostic build counted calls and existing cache misses at 1,733
indirect sites in the 14 hot partitions. It counted only the thread
issuing Present. Neither 200-frame window dropped any entries. Timings
from this instrumented build are excluded.

| Present boundaries | Calls | Cache misses | Active sites | Targets | Site and target pairs |
| --- | ---: | ---: | ---: | ---: | ---: |
| 1200–1400 | 7,486,028 | 428,424 | 799 | 490 | 1,085 |
| 1850–2050 | 7,457,018 | 424,827 | 790 | 484 | 1,074 |

The busiest call at 00011686 invoked two constructors 4,361 times per
frame. Of these, 3,465 went to 00188D91, which just copies ECX to EAX
and returns. The busiest miss site was 001C53D7 at 430 misses per frame.

Using only the first window, the experiment selected 60 target checks
at 54 call sites. It inlined 24 distinct small leaf functions and called
other known targets through their public symbols. Unexpected targets
retained the original indirect dispatch. In the second window the checks
would cover 21,678 calls and about 674 existing misses per frame. Most
of those calls already hit the cache.

Both builds passed checks for unique target mappings, continuation
exclusions, weak aliases for inlined bodies and unchanged fallback code.
For each build, 20,000 randomized comparisons under AArch64 QEMU tested
the compiled 00011674 loop against the ESP baseline with both known
targets and a synthetic fallback. These checks cover one loop. Its
compiled size grew from 284 to 424 bytes in both variants.

The first variant shares guest register stores and reloads across
branches. The second duplicates them inside each branch to give the
compiler more scope to eliminate memory traffic on known calls. Both
use the same targets, ESP passing and unit-W optimization. These were
separate launches on the grey Lite with fixed 1280×720, 4× filtering,
1020/460.8/1600 MHz and no shader compilation during measurement.

| Variant | Frames | FPS | Game CPU ms | GPU ms | Frames over 17.5 ms |
| --- | ---: | ---: | ---: | ---: | ---: |
| Baseline | 1,778 | 48.89 | 19.83 | 19.14 | 1,775 |
| Shared stores and reloads | 1,791 | 49.28 | 19.63 | 19.15 | 1,785 |
| Duplicated stores and reloads | 1,789 | 49.22 | 19.63 | 19.12 | 1,783 |

The roughly 0.20 ms game CPU improvement is small relative to the
remaining gap. Run variation could account for some of it. Both variants
remain experimental. Local evidence is in `out/goal720/{itarget,idevirt,isplit}/`,
`verify-isplit.py` and `budget.py` under `out/goal720/`.

### Remaining cost at fixed 720p

The fastest trial averaged 20.29 ms per frame. Reaching 16.67 ms requires
a 3.62 ms reduction in wall time. The overlapping game thread and GPU
must independently save at least 2.96 ms (15.1%) and 2.48 ms (13.0%).
Game-thread GPU wait averaged 0.06 ms. Across all 54 reporting intervals
in the three trials, even the lowest interval averages were 19.41 ms
game CPU and 18.46 ms GPU. Consistent 60 FPS would require additional
headroom beyond those average savings. This covers one opening view.

## Static mesh visibility on the Lite

The `meshvis` diagnostic paired the guest scope of 0019D5D1 with GPU
counter deltas around each DrawGeometry. After the slot fence signaled,
the renderer read vertex shader invocations, clipper output primitives,
fragment shader invocations and passing samples. The draw ordinals,
primitive types, starts and counts matched the game thread on all 2,823
draws. This run used the same fixed 720p scene, filtering and clocks.
The extra counter commands and logging invalidate performance comparisons.

| Present | All draws | Static mesh draws | With zero clipper output | Visits issuing draws | Visits with zero clipper output on every draw |
| --- | ---: | ---: | ---: | ---: | ---: |
| 1300 | 700 | 398 | 117 | 180 | 37 |
| 1600 | 717 | 412 | 123 | 188 | 42 |
| 1900 | 702 | 398 | 109 | 180 | 34 |
| 2200 | 704 | 398 | 117 | 180 | 37 |

Across these frames, 466 of 1,606 static mesh draws produced zero
clipper output, zero fragment invocations and zero passing samples.
They accounted for 73,722 of 352,798 static mesh vertex invocations.
Of these draws, 452 had possible stencil writes. Zero passing samples
alone cannot exclude stencil changes on failure. Conversely 124 draws
reported zero fragment invocations but positive passing samples.
The 150 visits with zero clipper output on every draw accounted for
458 draws. All visits still ran. The Ghidra export of 0019D5D1 shows
state changes outside the draw calls. See `out/goal720/meshvis/` for
`probe.py`, `mission.log` and `read.py`.

### Testing a common clip plane

A second capture checked the indexed vertex positions at Present 1300.
It used the first three floats of register 0 with implicit W of one,
multiplied by constants 104–107 in hardware order. The classifier
intersected the outside-plane bits of every referenced vertex with a
0.01 margin in homogeneous coordinates. It classified all 117 static
mesh draws with no clipper output and none of the other 281. This
result covers one camera and 12 vertex shader keys. The full draw
sequence in this frame contained 698 draws. See `out/goal720/meshplane/`.

The timed prototype restricted the test to four observed vertex shader
keys. Their live generated GLSL uses dot products with constants 104–107
for position. The keys were 5970696D280CAF74, 140875C02F376930,
3CC1EA263C67532C and B12C6E81F0025AAE. Across all draws in the capture,
363 matched those keys, float3 format and 28-byte stride. Of those, 94
were outside a common side plane and all 94 had zero clipper output.

The prototype runs after vertex assembly and target binding. It tests
the entire assembled range including unused vertices, drops the depth
planes, checks viewport constants and uses a wider margin of
0.05 + 0.005 × abs(W). It excludes sample queries. It stops testing a
draw as soon as the remaining set of possible planes is empty. The
game thread still performs the original scene traversal and capture.

| Fixed 720p | Frames | FPS | Game CPU ms | Render CPU ms | GPU ms | Main depth target ms |
| --- | ---: | ---: | ---: | ---: | ---: | ---: |
| Baseline | 1,778 | 48.89 | 19.83 | 11.61 | 19.14 | 13.70 |
| Common side plane | 1,773 | 48.86 | 19.81 | 11.49 | 18.95 | 13.51 |

The full 120-frame counter groups inside the measurement window recorded
152,564 rejected draws in 1,680 frames (90.81 per frame). The backend's
draw count includes those rejected after assembly. Of the 1,773 timed
frames, 1,763 exceeded 17.5 ms. The two launches differed by 0.19 ms
on the GPU with no throughput gain. Some of that difference may come
from variation between launches. The screenshots show the same scene
with moving water. They cannot establish equivalence across the game.

This remains a local experiment. A production version would require
verified shader semantics, conservative floating-point bounds and
validation of render state and resource side effects. The measured
return favors looking earlier in scene traversal for CPU savings and
at visible shaded fragments for GPU savings. See `out/goal720/meshcut/`
for `probe.py`, `cuts.py`, `targets.py`, `mission.jpg` and `mission.log`.

## Object bounds before mesh submission

Ghidra exports of 0020E9A3, 0019D5D1 and 00231B72 show position and
radius fields at offsets 0x68–0x74 in the first stack argument of
0019D5D1. A Lite capture recorded guest objects, view data, constant
registers 104–107, mesh entry and exit ticks and per-draw GPU counters.
The first attempt lost its host receiver before the first capture and
is excluded. The retry used the identical binary.

| Present | Draws | Visits | Mesh time ms | Visits with draws but zero clipper output | Time in these visits ms |
| --- | ---: | ---: | ---: | ---: | ---: |
| 1300 | 701 | 216 | 4.198 | 37 | 1.129 |
| 1600 | 720 | 224 | 4.596 | 42 | 1.243 |
| 1900 | 703 | 216 | 4.251 | 34 | 0.958 |
| 2200 | 700 | 216 | 4.223 | 37 | 1.197 |

Entry-to-exit times include probe overhead and any preemption. At
Present 1300 the object transform at offset 0x04 multiplied by the
view transform at offset 0x10C of the second stack argument reproduced
the first draw's position constants for all 180 visits issuing draws.
The maximum absolute element error divided by one plus the corresponding
absolute observed value was below 0.001 for each matrix.

Testing the four side planes with a margin of three in clip coordinates
identified 21 visits (57 draws, 0.508 ms) with the sphere and 19 visits
(55 draws, 0.481 ms) with the world bounds at offsets 0x4C–0x60.
Neither test classified a visit with nonzero clipper output as outside.
The matrix and bounds checks cover Present 1300 only. Local evidence
is in `out/goal720/meshbound/`, including `bounds.py`, `fit.py` and
`classify.py`.

### Temporary early exit at 0019D5FB

The diagnostic build used the title's existing return path at 0019DF84
when both the sphere and box were beyond the same side plane. It toggled
on at Presents 1500 and 2700, then off at 2100 and 3300. The game thread
logged the draws immediately before and after each change. Timings use
complete reporting intervals away from those captures. All intervals
were at fixed 1280×720, 4× filtering and 1020/460.8/1600 MHz in Lighthouse
with no shader compilation. The ESP convention was enabled.

The first build, `meshpre`, tested a captured view pointer. That address
changed between frames. All eight captured frames had zero candidates.
Even with zero marked draws on both sides, the first two draws appeared
or disappeared between each pair. The two sets of timing intervals
averaged 19.900 and 19.903 ms game CPU, 19.071 and 18.910 ms GPU.
A small observed GPU difference in subsequent runs is inconclusive.

The second build, `meshview`, restricted testing to the observed
perspective projection range. This is a scene-specific diagnostic.
Each of the four adjacent comparisons had 19 candidates on both sides,
with 55 draws in the unmodified visits. After excluding those draws
and the varying first two, the sequences matched for primitive, start,
count, shader handles and render and depth target headers. Hashes of
the render state and simple state arrays agreed for all matched draws.
Texture and position constant hashes changed for some draws. Many of
these changes occurred in the first build too. Two texture binding
changes on draws with counts 528 and 366 tracked the early exit.

| Meshview | Frames | FPS | Game CPU ms | GPU ms | Render CPU ms | Capture ms | Draws |
| --- | ---: | ---: | ---: | ---: | ---: | ---: | ---: |
| Control | 1,271 | 48.33 | 19.902 | 19.008 | 11.743 | 1.381 | 705.8 |
| Early exit | 905 | 49.80 | 19.473 | 18.896 | 10.878 | 1.286 | 651.6 |

A repeat, `meshstage`, recorded all four texture pointers and texture
modes for primitive 5 with count 366 or 528. For all 12 matching draws
at each of four transitions, pointers for stages used by the backend's
SampledStages function matched. Specifically, the two additional changes
affected stage 1 with mode word 0x401, which samples stages 0 and 2.
In two transitions a separate six-element draw also varied by one.
Its count ranged from zero to three even in the pointer-based run.
The comparison cannot establish why this draw varied or rule out
other state changes.

| Meshstage | Frames | FPS | Game CPU ms | GPU ms | Render CPU ms | Capture ms | Draws |
| --- | ---: | ---: | ---: | ---: | ---: | ---: | ---: |
| Control | 1,276 | 48.64 | 19.923 | 18.975 | 11.748 | 1.371 | 706.1 |
| Early exit | 902 | 49.68 | 19.467 | 18.921 | 10.881 | 1.277 | 651.1 |

The game thread saved 0.43 and 0.46 ms in the two runs. Of 1,807
early-exit frames, 1,805 exceeded 17.5 ms. The prototype remains
outside the normal build. The projection gate is specific to the
capture, bounds have only been checked against GPU output at one
view, and suppressing guest calls could affect subsequent state.
Local build scripts, logs and comparisons are under
`out/goal720/{meshpre,meshview,meshstage}/`. Run each `report.py`
and the last directory's `stage.py` to reproduce the measurements.

## Moving-camera validation and opt-in build

The `meshpan` diagnostic left every draw enabled. A frame-based input
script turned the camera horizontally and vertically from the Lighthouse
starting location. The predicate accepted perspective projections with
positive X and Y scales, replacing the earlier narrow field-of-view gate.
It marked a visit only when both the box and sphere were outside the
same side plane with three clip units of slack.

Every 50 frames from Present 1150 to 2950 the test paired the game-thread
draw list with GPU measurements using ordinals, primitive, start and count.
All 20,610 draws matched across 37 samples with 36 distinct recorded
forward vectors. Across 3,686 visits passing the projection gate, 401
were marked. All 1,165 draws under those visits produced zero clipper
output, zero fragment invocations and zero passing samples. They accounted
for 201,552 vertex invocations. Marked draw counts varied from zero to
63 per sampled frame. See `out/goal720/meshpan/` for the input script,
diagnostic build sources, log and counter checks. These timings include
expensive instrumentation and are excluded from FPS comparisons.

To try the optimization, set `PASS_ESP=1 MESH_CULL=1` when running
`switch/build.sh` for sc3. The default stays off. The transformation
requires the recognized 0019D5D1 translation and weak alias. It inserts
a check at 0019D5FB after the original early outs, restricts it to caller
0020EBF1 with the secondary pass flag clear, and branches to the existing
0019DF84 epilogue. The helper also checks for bounded coordinates and
a sphere center inside the box. Replaying all 216 visits from the
earlier Present 1300 capture selected the same 19 visits and 55 draws.
The host test in `switch/tools/test_mesh_cull.cpp` checks boundaries and
20,000 randomized inputs against a double-precision corner and sphere
test. Run it with a C++20 compiler and assertions enabled.

The diagnostic cannot establish that the title's bounds enclose every
animated or displaced vertex in other levels. It also cannot prove
that all state updates inside skipped guest calls are redundant.

### Integrated mesh check on the Lite

The opt-in build completed with 3,171 direct calls to 742 ESP entries.
A separate timed NRO linked the same generated objects with the fixed
720p benchmark host. Both links passed weak-alias verification. The
ordinary opt-in NRO keeps the normal resolution policy.

| Fixed 720p, 4× filtering | Frames | FPS | Game CPU ms | GPU ms | Render CPU ms | Draws |
| --- | ---: | ---: | ---: | ---: | ---: | ---: |
| ESP baseline | 1,778 | 48.89 | 19.83 | 19.14 | 11.61 | 705.9 |
| ESP and mesh check | 1,821 | 50.13 | 19.27 | 18.87 | 10.79 | 650.2 |

The benchmark measured 26.818–63.147 s at 1020/460.8/1600 MHz.
No shaders compiled during the window. Of the 1,821 frames, 1,817
exceeded 17.5 ms. The averages still exceed the 60 FPS budget by
2.60 ms on the game thread and 2.20 ms on the GPU. These were separate
launches, and the earlier alternating runs showed GPU variation.

The host receiver terminated after the measurement window and screenshot
at 65.179 s. A separate check under the Lite lock confirmed the return to
Sphaira and absence of the temporary NRO. See `out/goal720/meshbuild/`,
`out/goal720/meshfixed/` and `out/goal720/verify-meshfixed.py`.

## Collision tree during the level update

Of 15,233 earlier game-thread samples, 4,165 passed through 001F80D5
and 242 of those stopped in the native plane tree walk. Of these, 168
had the path 00183DB0 → 001F45E5 → 001851D5 → 0017CFBD → 0017CEA7
→ Walk. The read-only Ghidra export for 001F771A helped follow the
actor tick into the virtual callbacks. See `out/goal720/level/ghidra/`
and `out/goal720/liteprof/levelcost.py`.

The walk now multiplies XYZ components together in one vector instruction
for each of the extent and point calculations. Lane four is cleared
before arithmetic. The sign mask leaves negative zero untouched. The
original scalar addition order, x87 precision steps, last negative X or Y
product in XMM2 and NaN fallback are preserved. The linked ARM64 walk
shrank from 1,908 to 1,752 bytes.

The Lite measured both routines in one build over frames 1100–3299.
Each group used the old, new, new and old implementations in that order.
The test measured elapsed system ticks around each top-level walk and
logged the totals at Present. These include calls made by the walk and
preemption. It used the experimental ESP and mesh bounds settings at
fixed 1280×720, 4× filtering and 1020/460.8/1600 MHz.

| Implementation | Frames | Calls | Mean µs/frame | Median µs/frame | P90 µs/frame |
| --- | ---: | ---: | ---: | ---: | ---: |
| Scalar | 1,100 | 49,545 | 430.11 | 434.09 | 479.78 |
| Vector | 1,100 | 49,542 | 390.34 | 392.58 | 435.31 |

The vector path saved 39.77 µs per frame (9.2% of this routine) and
was faster in 511 of 550 groups. Restricting the comparison to the
548 groups with equal call counts gave 39.78 µs and 509 wins.
See `out/goal720/walkab/report.py` and `mission.log`.

The regression test extracts the generated guest walk, plane helper
and three list routines. It redirects guest recursion to the reference
implementation and reserves capacity so the allocator is never needed.
It checks all context bytes and a 16 KiB guest buffer for 20,000
randomized traversals including signed zeros, subnormals, arbitrary
float bits and varying x87 precision control. It does not exercise
reallocation. Run it from the repository root with the generated sc3
sources and SDK.

```sh
python3 switch/tools/test_tree.py --sdk out/nxlink/sdk --gen out/nxlink/gen
```

The check passed with host GCC, Clang, GCC address and undefined behavior
sanitizers and a freestanding devkitA64 build under QEMU. The ARM64
disassembly and relocations of the timed standalone hot_box object
matched the rebuilt normal object. Normal and experimental NRO builds
completed.

### Fixed 720p verification without walk timers

The experimental build with the vector walk averaged 49.93 FPS over
1,816 Lighthouse frames (26.801–63.174 s) at 1280×720, 4× filtering
and 1020/460.8/1600 MHz. No shaders compiled. Of these frames, 1,807
took longer than 17.5 ms. The previous launch averaged 50.13 FPS.
The separate launches show no measurable improvement in overall FPS.

Game CPU averaged 19.37 ms with 0.072 ms of GPU wait reported separately.
GPU work averaged 18.85 ms. The two overlap, so reaching 16.67 ms requires
at least 2.70 ms less game CPU work and 2.18 ms less GPU work on average,
plus margin for pacing and heavier scenes. See
`out/goal720/verify-walk.py` and `out/goal720/walk-check.json`.

## Identity gamma at native display size

The Lite rotated three display shaders every 300 frames in a single
Lighthouse launch with ESP passing, mesh culling and the vector tree walk.
Every 100-frame sample showed an identity ramp and an unscaled image at
the display origin. The table uses complete reporting intervals between
26 and 65 seconds and excludes intervals crossing a shader change or
starting within 120 ms of one. GPU timestamps include the display pass
but exclude waiting for the swapchain image.

| Display shader | Frames | Display ms | Total GPU ms |
| --- | ---: | ---: | ---: |
| Filtered image and gamma table | 406 | 0.590 | 18.744 |
| Direct texel and gamma table | 403 | 0.607 | 18.841 |
| Direct texel with identity gamma | 405 | 0.348 | 18.401 |

The 0.242 ms saving in the last row is specific to the display pass.
Other GPU work varies with animation. The renderer checks all 768 ramp
bytes on updates. A custom ramp, scaling, an offset viewport, another
image format or a missing shader keeps the original filtered path.
The new shader still outputs opaque alpha. See `out/goal720/gamma/` for
the trial and `report.py`. The untested alternate lookup for nonidentity
ramps in the trial is excluded from the renderer.

The extracted host check in `out/goal720/direct/check.py` passed all
196,608 single-byte gamma cases, geometry, format, missing shader and
8-bit channel round trips. This verifies selection and arithmetic on the
host. It does not compare the two GPU images pixel for pixel.

The integrated fixed-720p build ran at 1020/460.8/1600 MHz and 4×
filtering with no shader compilations over 26.741–63.097 seconds.
The display pass averaged 0.356 ms (interval range 0.33–0.41), down
from 0.601 ms (0.58–0.63) in the preceding vector walk run. GPU time
fell from 18.85 to 18.63 ms while game CPU held at 19.38 ms. The
1,817 frames averaged 49.98 FPS and 1,809 exceeded 17.5 ms. The
remaining average deficits are 2.71 ms game CPU and 1.96 ms GPU.
The normal build also compiled. See `out/goal720/verify-direct.py`,
`out/goal720/direct/targets.py` and the mission log and screenshot.

## Deferred state before draw submission

The earlier game-thread samples included 160 in SyncDeferred. Guest
inline setters can change these tables, so the renderer still checks
176 bytes of render states and 88 bytes at each of four texture stages
on every draw. Each changed range sets the same 64-byte piece marks as
before. The new implementation specializes the offsets at compile time
and combines the marks into one atomic update under the device lock.
Static assertions require all ranges to fit in the same 64-bit word.

The Lite alternated old, new, new and old on frames 1100–3299 at fixed
1280×720 in Lighthouse. Elapsed ticks around each call include timing
overhead and preemption. Both functions were out of line. The ARM64
code size increased from 476 to 832 bytes.

| Version | Frames | Calls | Mean µs/frame | Median µs/frame | P90 µs/frame |
| --- | ---: | ---: | ---: | ---: | ---: |
| Per-range marks | 1,100 | 717,107 | 277.07 | 274.38 | 285.73 |
| Combined marks | 1,100 | 717,057 | 253.45 | 250.47 | 262.81 |

The change saved 23.63 µs per frame (8.5% of the timed routine).
It was faster in 528 of 550 groups. No group had identical call counts
across all four frames. Dividing each frame by its own call count gave
a mean saving of 36.22 ns per call, also faster in 528 groups.
See `out/goal720/syncab/report.py` and `mission.log`.

The extracted host test in `out/goal720/syncab/test.py` compared both
state arrays and every dirty word with the original implementation.
All 50,000 cases passed under GCC address and undefined behavior
sanitizers, including individual guest word changes, random writes
and preexisting marks. The normal Switch build compiled successfully.

The integrated SyncDeferred ARM64 disassembly and relocations matched
the timed version after normalizing its name. The fixed-720p NRO with
`CT_VERIFY_STATE=1` reported 1,484,659 state captures and 9,280,331
resource lookups checked at 68.359 s with zero differences in either.
These checks compare capture with full renderer state. The host test
separately checks the guest-to-renderer updates. Verification adds work
to each draw, so this run is excluded from FPS comparisons. See
`out/goal720/syncfinal/mission.log`.

## Direct inlining with profiled indirect calls

Two optional build settings extend the ESP experiment. The following
command builds the combined version with normal startup and dynamic
resolution defaults. Use an output directory separate from release
builds. Omit GUARD_ICALLS to build the direct-only version.

```sh
PASS_ESP=1 MESH_CULL=1 INLINE_LEAVES=1 GUARD_ICALLS=1 \
    bash switch/build.sh -s out/nxlink/sdk -g out/nxlink/gen -o out/leaf-test
```

INLINE_LEAVES gives the compiler local copies of 155 private entries
at 725 direct call sites. It selects leaf translations of up to 100 lines
and retains the original public and private entries. GUARD_ICALLS uses
the earlier Lighthouse profile in `config/sc3-indirect.json`. It checks
60 targets at 54 indirect sites, including 24 distinct inlined callees.
A hit sets last_icall and executes the known target. Other targets keep
the original cached call. The generator requires an exact mapping file
digest, unique function addresses and exclusion from continuation
addresses. It checks weak aliases for inlined entries before and after
linking. Neither setting is enabled by default.

| Hot object files | ARM64 instructions | SP/FP accesses | Other loads/stores | CALL26 relocations |
| --- | ---: | ---: | ---: | ---: |
| ESP and mesh check | 452,901 | 16,027 | 184,594 | 8,343 |
| Direct inlining | 463,907 | 13,702 | 190,048 | 7,658 |
| Both | 464,747 | 13,727 | 190,280 | 7,678 |

These static counts cover all 14 hot object files before linker garbage
collection. The larger footprint includes code duplicated at callers.
The rebuilt normal-start variants matched the respective trial objects
in disassembly and relocations across all 14 partitions. Nine generator
tests passed. The direct experiment passed 20,000 ARM64 QEMU comparisons
of the 00051CF6 chain including two inlined calls to 0004D56A. The
combined build also passed the 20,000-case 00011674 indirect test with
known targets and a fallback. These tests cover selected paths only.

| Fixed 1280×720 | Frames | FPS | Game CPU ms | GPU ms | Render CPU ms | Draws |
| --- | ---: | ---: | ---: | ---: | ---: | ---: |
| Earlier display optimization | 1,817 | 49.98 | 19.38 | 18.63 | 10.79 | 650.1 |
| Direct inlining | 1,847 | 50.79 | 18.98 | 18.64 | 11.24 | 650.3 |
| Both | 1,886 | 51.92 | 18.46 | 18.64 | 11.13 | 649.9 |

The two new Lite runs include combined deferred marks, estimated at
0.024 ms in isolation. All three kept ESP passing, mesh culling, 4×
filtering and clocks of 1020/460.8/1600 MHz. No shaders compiled in
the measured windows. The combined run measured 27.454–63.782 s
and the subsequent direct-only run measured 27.520–63.882 s.
The 0.52 ms game CPU difference between the two may include code
layout and run variation. The combined run spent 0.268 ms waiting
for the GPU. Of 1,886 frames, 1,878 exceeded 17.5 ms. Reaching the
16.67 ms budget requires at least another 1.79 ms of game CPU savings
and 1.97 ms on the GPU, plus headroom for frame pacing.

Local evidence is under `out/goal720/leafmix/` and
`out/goal720/leafonly/`, with `verify-leafmix.py` and
`verify-leafonly.py` in the parent directory. The normal-start NROs
are named `chaostheory.nro`. Hardware runs used the scripted
`ct720r1.nro` variants with fixed resolution and the existing hashed
shader cache. Both launches returned to the loader and removed their
temporary NRO after verifying its hash.

## Glow sampling at native 720p

Two draws into 256×256 targets read the upscaled scene through a 3×3
box. The four texture stages each use a different coordinate, with the
last three reusing the first result when the coordinates agree within
2% of a tap step. A Lite trial tested a single branch around all three
additional boxes, retaining each individual coordinate test to select
its result. A separate diagnostic forced all four stages to use the
first result, potentially changing the image.

| Shader | Frames | 256×256 GPU ms | Main depth target ms | Total GPU ms |
| --- | ---: | ---: | ---: | ---: |
| Original | 1,448 | 1.440 | 13.660 | 18.855 |
| Grouped checks | 932 | 1.427 | 13.704 | 18.899 |
| Forced reuse | 834 | 1.517 | 13.359 | 18.613 |

The original, grouped and forced windows alternated in one run with
the combined recomp options. These intervals kept 1280×720, 4× filtering,
1020/460.8/1600 MHz and zero shader compilations. The grouped shader
saved only 0.013 ms on the affected targets. Forced reuse increased
their cost. Its lower total GPU time coincided with lighter work on the
main depth target. Neither change is enabled. See
`out/goal720/glowab/{analysis,targets,shaders}.py` and `mission.log`.

### Optional two-tap cap

A second launch alternated the original sampling grid and the existing
`CT_GLOW_TAPS=2` option twice, ending on the original. The 720p scene
resolution and 4× filtering remained fixed and no shaders compiled in
the five retained intervals.

| Glow taps per axis | Frames | FPS | Game CPU ms | GPU ms | 256×256 ms | 128×128 ms | GPU wait ms |
| --- | ---: | ---: | ---: | ---: | ---: | ---: | ---: |
| Default | 1,244 | 51.36 | 18.73 | 18.66 | 1.439 | 0.285 | 0.175 |
| Two | 940 | 51.80 | 18.68 | 17.75 | 0.716 | 0.197 | 0.028 |

The two smaller targets together saved 0.811 ms. Main depth work also
varied by 0.103 ms across the two sets of intervals. The lower GPU wait
left the game thread limiting frame rate. With the cap, 935 of 940
frames exceeded 17.5 ms. The averages still require 2.02 ms less game
CPU and 1.08 ms less GPU time to meet 16.67 ms.

The cap changes the glow filter and may miss highlights between samples.
The screenshot taken during the second two-tap interval is a visual
check only. Motion artifacts and other scenes remain untested. The
default stays unchanged. See `out/goal720/glowgrid/` for the log,
screenshot, `analysis.py`, `alternating.json` and `targets.py`.

## Direct calls remaining after the combined recomp changes

A counter build instrumented 6,313 translated direct call sites across
the 14 hot partitions. It counted only calls on the thread issuing
Present. Per-site totals reconcile with both frame-window totals. These
counts cover the selected generated partitions. They do not include
indirect calls, native code internals or other partitions.

| Present boundaries | Active sites | Calls | Inlined/frame | Other private leaves/frame | Nested private/frame | Public/frame |
| --- | ---: | ---: | ---: | ---: | ---: | ---: |
| 1200–1400 | 2,893 | 17,397,548 | 27,865 | 5,105 | 30,730 | 23,288 |
| 1850–2050 | 2,868 | 17,312,286 | 27,779 | 5,050 | 30,518 | 23,214 |

The public category includes native overrides. Nested private covers
private calls excluded by the leaf-body check, including bodies with
their own guest calls. Diagnostic timings are excluded. Local evidence
is in `out/goal720/dcalls/`. The coverage report uses both the partition
and the guest PC because some guest addresses have multiple translations.

The first window selected 372 sites calling 174 additional functions.
Each selected site averaged at least ten calls per frame. The experiment
allowed up to 260 lines and nested direct calls, excluding per-partition
indirect caches, recursion into the same function and static locals.
It expanded one additional level, retaining all original guest stack,
context and call operations. These sites covered 23,407 calls/frame in
the first window and 23,137 in the second. The object instruction count
grew from 464,747 to 495,550 and SP/FP accesses from 13,727 to 13,948.
Reversing the rewrite reproduced all 14 input sources and all 742
private entries retained weak public aliases.

The allocation path 00231367 → 0008B919 passed 20,000 comparisons of
the original and expanded ARM64 objects under QEMU. The test compared
guest context, stack pointer and 4 KiB of memory with DF clear. It
used a stub for 00056DD5 on the allocation slow path. This exercises
one inline site. See `out/goal720/expand/{gen,check,obj}.py` and
`test.sh`.

### Narrow conversion experiment

The conversion helper 003545B0 received 4,106 direct calls per frame
in the first window. Of these, 1,320 came from 001290A1 and 1,080
from 001D2626. A separate build used the previous combined inlining
policy with local copies of the native helper at 76 sites across 16
callers averaging at least five calls per site per frame in the first
window. These sites covered 4,063 and 4,047 calls per frame. The helper
kept the original rounding, residual correction and guest stack writes.
Removing the helper definitions and restoring the 76 original calls
reproduced the input sources. Static instruction count grew to 468,212.

An ARM64 QEMU test compared the actual 001D2626 caller objects over
200,000 cases, including guest aliases, varying control words and
arbitrary float bit patterns. The original build used the native helper.
The inlined build matched guest registers, returned ESP and 512 bytes
of guest memory in every case. The test does not cover the other 15
callers. See `out/goal720/ftinline/test.sh`.

| Lighthouse, 1280×720 and two-tap glow | Frames | FPS | Game CPU ms | GPU ms | Over 17.5 ms |
| --- | ---: | ---: | ---: | ---: | ---: |
| Earlier combined build in alternating glow test | 940 | 51.80 | 18.68 | 17.75 | 935 |
| Additional 372 translated sites | 1,882 | 51.63 | 18.68 | 18.01 | 1,872 |
| Native conversion at 76 sites | 1,902 | 52.27 | 18.47 | 17.86 | 1,893 |

Both new runs used the 1020/460.8/1600 MHz clocks and 4× filtering.
They measured 26.678–63.131 and 27.706–64.096 seconds with zero shader
compilations. The comparison spans separate launches and the first row
uses two shorter windows. The earlier combined build with original glow
already measured 18.46 ms game CPU on a separate launch. Neither new
change has a demonstrated repeatable CPU gain. Both remain local
experiments. At 52.27 FPS, the average frame interval still needs to
fall by 2.47 ms and the overlapping CPU and GPU work exceed budget by
1.80 and 1.20 ms. See `out/goal720/verify-expand.py`,
`out/goal720/verify-ftinline.py` and the respective mission logs.

## Remaining frame time at 720p

The combined direct and indirect build averaged 19.26 ms per frame in
Lighthouse. Its median reporting window had a 19.09 ms median and a
19.94 ms 90th percentile. A 60 FPS average requires cutting 2.60 ms
from the average interval, or about 13.5%. A steady 60 requires more
on slower frames. Even an ideal GPU would leave 18.455 ms of game CPU
work, equivalent to at most 54.2 FPS if that workload stays fixed.
Conversely the 18.636 ms GPU workload alone limits output to 53.7 FPS.
The two costs overlap. These limits apply to this camera and the
measured handheld clocks. Other levels and moving cameras need their
own validation. See `out/goal720/leafmix-check.json`.

### Additional mesh bounds

At Present 1300 the offline check combined pairs and triples of frustum
side planes with nonnegative weights to eliminate one or two normal
components. Among 18 remaining visits with no clipper output, the box
alone identified three more visits to one actor. The sphere did not
confirm any additional rejection. The conservative check stays unchanged.
See `out/goal720/meshbound/remaining.py` and `edges.py`.

### Lighting texture packing

A separate Lite capture found identical sampler settings and stable
texture addresses on stages 0 and 2 across 18 draws. The vertex shader
writes R10.wy to both coordinate pairs. The six BC1 levels of each
128×128 texture contain 21,840 texels. Both textures decoded as opaque.
Stage 0 differed by at most one code value between RGB channels.
See `out/goal720/lightdata/analyze.py` and `light.vert`.

A test-only shader sampled one RGBA8 texture with stage 2 normals in
RGB and mean stage 0 brightness in alpha. The trial assumes a single
unchanging texture pair and approximates the original color. It has
no general cache invalidation. The Lite alternated the original and
packed paths in Lighthouse. GPU timestamps cover three 40-vertex draws
per sampled frame. Fragment counts vary with the scene, so costs below
are normalized by the total number of fragment shader invocations.
Every sampled draw had equal fragment and passing sample counts.

| Path | Sampled frames | ms per million fragments | Timed frames | Game CPU ms | GPU ms | FPS |
| --- | ---: | ---: | ---: | ---: | ---: | ---: |
| Original | 41 | 0.6819 | 1,546 | 18.86 | 18.56 | 51.04 |
| Packed | 28 | 0.6109 | 1,025 | 18.95 | 18.29 | 50.71 |

At 5.3 million fragments the normalized difference implies 0.38 ms
saved on these draws. Whole-frame GPU time improved by 0.27 ms with
no demonstrated FPS gain. The five timed windows used fixed 1280×720
at 1020/460.8/1600 MHz with zero shader compilations. Counters were
enabled and a screenshot was taken during the second packed interval.
The experiment stays outside the normal renderer. See
`out/goal720/litpack/{paired.py,analysis.py,mission.log}`.

## Tracking bound resources on the game thread

The experimental device code maintains the occupied texture, palette and vertex stream
bits under its lock, including the temporary stream used for DrawUp.
SendResources adds the two current target bits and reserves all three
records together. It still rereads every live guest header. The contents
can change even when the pointer stays the same. The periodic full check
and CT_VERIFY_STATE compare occupancy with a scan of all 26 fields.

The test build alternated scan, tracked, tracked, scan on Presents
1100–3299 in Lighthouse. Both paths ran out of line with the same
timer around SendResources. Binding updates ran in both cases outside
the timed region. Elapsed time includes preemption.

| Capture method | Frames | Calls | Mean µs/frame | Median µs/frame | P90 µs/frame |
| --- | ---: | ---: | ---: | ---: | ---: |
| Scan | 1,100 | 723,978 | 380.34 | 376.09 | 396.19 |
| Tracked | 1,100 | 723,954 | 281.59 | 278.02 | 295.20 |

Tracking saved 98.75 µs per frame inside this routine. It won all 550
groups, including when normalizing by call count (150 ns per call).
No group had identical counts across all four frames. See
`out/goal720/slotab/report.py`. The earlier verification prototype
reported zero differences across 897,406 captures and 5,498,338
resource lookups at 47.379 s and no occupancy mismatches.

The integrated code passed 30,000 ARM64 cases under QEMU comparing
the serialized records, lookup counts, slot caches and use tables to
the original implementation with and without the occupancy check.
See `out/goal720/slotfinal/test.py` and `test.sh`. The host test
`switch/tools/test_resource_slots.cpp` also passed 100,000 binding
updates under GCC address and undefined behavior sanitizers.

### Whole-frame comparison

The integrated trial used the combined ESP, mesh and inlining settings.
At fixed 1280×720 and 4× filtering with 1020/460.8/1600 MHz clocks it
averaged 51.20 FPS across 1,860 frames at 27.569–63.900 s. No shaders
compiled. The periodic checks reported no differences. Compared with
the earlier 51.92 FPS run, capture fell from 1.228 to 1.208 ms while
game CPU rose from 18.455 to 18.764 ms and GPU rose from 18.636 to
18.782 ms. The state portion of draw capture fell from about 1.43 to
1.38 µs per draw. The remainder of draw capture rose by about 0.02 µs
per draw. This does not account for the overall CPU increase. These
are separate launches with different code placement. The timed routine
alone cannot establish a net gain.

The change and test remain isolated in `out/goal720/slotfinal/slots.patch`.
The original path stays in the source tree. Apply the patch from the
repository root to reproduce the experiment. See `verify-slotfinal.py`
and `slotfinal-check.json` in `out/goal720/`. The normal-start trial NRO
is in `slotfinal/chaostheory.nro`. All 14 hot partitions matched the
scripted run in ARM64 disassembly and relocations. The Lite returned to
the loader, removed its temporary NRO and was released after each run.

## Four-row coordinate transforms

The earlier 15,233-sample profile attributed 274 self samples to
00040F13. Its native implementation transforms an origin and three
axes. A trial loaded the coordinates and matrix with two deinterleaving
NEON loads, then rotated two rows per FP64 vector. Only the final
row's products survive as x87 temporaries. The second version also
widens the matrix coefficients in pairs and uses the existing code
for reduced precision.

The Lite alternated each candidate against the existing implementation
in groups of four frames (original, candidate, candidate, original).
Present 1100 through 3299 used the same fixed 1280×720 Lighthouse
scene with 4× filtering and 1020/460.8/1600 MHz clocks. Timers include
preemption and tick reads. In the first launch all 3,371,645 calls
used full precision. The first version reduced mean time from 360.22
to 310.12 µs/frame, winning 541 of 550 groups. The subset of 494
groups with identical call counts saved 49.99 µs/frame.

The second version is in `out/goal720/coordfinal/transform.patch`. All 3,326,893
calls in its timed windows used full precision. The existing code
handles reduced precision. Both paths retain the overlap and NaN
fallback to the recompiled function before writing any results.

| Version | Calls | Mean µs/frame | Median µs/frame | P90 µs/frame |
| --- | ---: | ---: | ---: | ---: |
| Original | 1,663,517 | 349.51 | 344.58 | 362.76 |
| Paired coefficients and rows | 1,663,376 | 289.27 | 286.22 | 299.37 |

The saving was 60.24 µs/frame, faster in 548 of 550 groups. The
484 groups with identical counts saved 60.00 µs/frame with 482 wins.
The 24-bit mode has no timing data in this scene. The full caller
grew from 1,992 to 2,376 bytes including the reduced precision path.
Disassembly for the timed function and both final builds matches after
normalizing branch addresses. No fused multiply-add appeared. See
`out/goal720/{coordpair,coordwide}/report.py` and `coordfinal/obj.py`.

Each candidate passed 200,000 ARM64 comparisons under QEMU against
the scalar implementation with randomized control words, arbitrary
float bits, aliases and unaligned addresses. The tests compare the
complete guest context and 1 KiB of memory with a stub for fallback.
The expanded guest tests also exercise partial overlap on either
side and NaNs in each input row and column. The 15,000 guest calls
passed on host with sanitizers and in a freestanding ARM64 build.
See `out/goal720/coordwide/test.sh`, `coordfinal/guest.cpp` and
`switch/tools/test_coords_guest.cpp`.

The integrated run with the call timers removed measured 51.07 FPS
over 1,856 frames from 27.436 to 63.775 s. It used the combined ESP,
inlining and mesh settings. Game CPU averaged 18.758 ms, GPU 18.789 ms
and render CPU 11.028 ms. No shader compiled and 1,847 frames exceeded
17.5 ms. This is slower than the previous 51.92 FPS launch. The
isolated saving does not establish a whole-game improvement. The linked
addresses of 0019D5D1, 0020E9A3, 001F80D5 and 00264604 moved forward
by 0x1A0 bytes relative to the earlier build. Code layout and launch
variation remain possible confounders. The normal-start NRO is
`out/goal720/coordfinal/chaostheory.nro`. The Lite ran its scripted
fixed-720p counterpart. See `out/goal720/verify-coordfinal.py`.
All three runs returned to the loader, removed the hash-matched
temporary NRO and released the Lite.

### Controlling for layout

A further diagnostic used the compact first version with both precision
modes. It inlined the implementation at the original public entry and
added 524 bytes of unused space after its return. Comparing the complete
29,502,000-byte text sections against the earlier combined build found
1,893 differing bytes, all within the original 00040F13 body. Read-only
and initialized data sections matched byte for byte. The exception
unwind section grew by 16 bytes. The exact padded ARM64 object passed
the 200,000-case scalar comparison. See `out/goal720/coordplace/pad.sh`
and `check.py`. The padding is specific to these builds and stays out
of the source tree.

| Fixed 720p build | Frames | FPS | Game CPU ms | GPU ms |
| --- | ---: | ---: | ---: | ---: |
| Earlier combined build | 1,886 | 51.92 | 18.455 | 18.636 |
| Paired coefficients and rows | 1,856 | 51.07 | 18.758 | 18.789 |
| Compact paired rows with matching layout | 1,866 | 51.33 | 18.681 | 18.681 |
| Repeat of earlier combined binary | 1,881 | 51.77 | 18.465 | 18.707 |

The repeat used the same SHA-256 verified NRO as the first row.
All windows had zero shader compilations and about 650 draws/frame.
The compact build and repeat ran for 27.671–64.019 and 27.471–63.796 s.
Both returned to the loader and removed their benchmark NRO. See
`verify-coordplace.py` and `verify-coordrepeat.py` in `out/goal720/`.
The two candidate launches were slower overall. Matching layout did
not produce a measurable improvement against either baseline. The
experiments remain separate from normal builds.

The ARM64 regression tests can now run with the Switch compiler and
QEMU user mode. Both the candidate and the restored implementation
passed the 400,000 arithmetic and 15,000 guest comparisons.

```sh
DEVKITPRO=/opt/devkitpro python3 switch/tools/test_coords.py --sdk out/nxlink/sdk --devkit-qemu
```

## Full-screen alpha and RGB passes

Revisiting the static mesh counter capture at Present 1300 found 44
visits with nonzero clipper output and zero passing samples (77 draws).
Of those draws, 61 allowed stencil writes. Zero passing samples alone
cannot justify skipping these calls. The largest visible visit shaded
200,734 fragments on each of seven draws. See
`out/goal720/meshbound/occlusion.py` and `multipass.py`.

A separate Lite capture at Presents 1300 and 1600 recorded 641 and
658 draws with matching shader, blend, stencil, texture and counter
records. It used the combined ESP, inlining and mesh settings. Several
mesh passes use destination alpha to weight subsequent lighting. Two
consecutive full-screen draws instead wrote disjoint channels. See
`out/goal720/passes/read.py` and the captured GLSL.

| Shader label | Draw at 1300 | Draw at 1600 | Output | Passing samples per draw |
| --- | ---: | ---: | --- | ---: |
| 97F61E206EF44F56 | 217 | 222 | Add to alpha | 921,600 |
| F867D59D9135616C | 218 | 223 | Replace RGB with black | 921,600 |

The first reads the current color target through a feedback copy.
The second uses a zero color constant with fog disabled. Depth and
stencil tests were off. A diagnostic made the first draw use ZERO,
ZERO blending on RGB while retaining ONE, ONE on alpha. It omitted
the following black draw. Across two enabled intervals all 1,636
first draws had a matching second draw at the pipeline setup point.
The test assumes that pairing in advance. A correct general version
would need to verify both commands and coverage before combining them.

The measured two-draw pass fell from about 1.03 to 0.83 ms. The
five steady windows averaged 51.31 FPS original (1,554 frames) and
51.04 FPS combined (927 frames), with GPU times 18.66 and 18.71 ms.
A screenshot during the second enabled interval may affect that window.
No net FPS improvement is established. The experiment remains in
`out/goal720/rgbmerge/`. See `analysis.py`, `cost.py` and `mission.log`.

### Alternating color targets

A second diagnostic kept the black draw and replaced the preceding
feedback copy. The alpha draw sampled the old color image, fetched RGB
and alpha at the integer pixel coordinate and wrote all channels to a
second image. The shader added the saturated source alpha to the old
alpha. The original path uses hardware additive blending.

The Lite alternated paths in one Lighthouse launch at fixed 1280×720,
4× filtering and 1020/460.8/1600 MHz. There were 1,648 swaps across
the two enabled intervals. No shaders compiled in the five steady
measurement windows.

| Path | Frames | FPS | Game CPU ms | GPU ms | Color target without depth ms |
| --- | ---: | ---: | ---: | ---: | ---: |
| Original | 1,556 | 51.37 | 18.69 | 18.76 | 2.548 |
| Alternate target | 942 | 51.89 | 18.61 | 18.21 | 2.173 |

The affected pass including feedback fell from 1.298 to 0.930 ms
(six and four samples). The separate depth target also varied by
0.157 ms, so the entire GPU difference cannot be attributed to the
change. The observed FPS is within the range of earlier combined
builds. See analysis.py, targets.py and cost.py in
`out/goal720/fbflip/`.

A separate comparison rendered both paths from the same input every
100 frames from Present 1200 through 2300. It read back both BGRA8
images before the black draw and continued with the original result.
All RGB bytes matched across 11,059,200 pixels. In each frame one
alpha value differed by one code. The comparison included 2,258,455
partially transparent pixels. See `out/goal720/fbcheck/report.py`.
Readback runs are excluded from timing results.

Rounding the source alpha to the nearest even 8-bit value before
adding it increased the mismatch count to 81,512 across a further
12 captures. RGB still matched and the maximum alpha error was one
code. See `out/goal720/fbround/report.py`. Both variants remain
diagnostic only. In addition to the alpha differences, the alternate
target assumes exactly one fragment per pixel. The sample total alone
cannot rule out holes and overlapping triangles in other draws.

## Game thread after ESP passing, mesh culling and inlining

The Lite profiled the exact combined NRO (SHA-256
`a334725e2d2ee2c0fce72e62a8b3dab1da29fc04d3c6578e7312d49cd4e7381c`)
at 800 Hz and 96 stack frames. The first export finished at 45.621 s.
The next two intervals achieved 762.6 and 761.7 Hz with no failures
pausing, reading or resuming the game thread. Subtracting the histograms
at 33.064 and 65.679 s gives 15,245 samples. All 4,588 paths reconcile
with PC, self and inclusive totals. No samples were dropped in that block.
The final export was interrupted by the timed exit. The analysis uses
the log through the second completed export at 73.525 s. See
`out/goal720/mixprof/{full.log,mission.log,prepare.py,report.sh}`.

| Path | Inclusive samples | Share | Self samples |
| --- | ---: | ---: | ---: |
| Scene rendering 00236EEB | 9,366 | 61.44% | 37 |
| Object dispatch 0020E9A3 | 5,359 | 35.15% | 169 |
| Level tick 001F80D5 | 4,215 | 27.65% | 136 |
| Static mesh 0019D5D1 | 2,943 | 19.30% | 277 |
| Threaded::SendState | 718 | 4.71% | 388 |

These paths overlap. SendState had the highest self count. Of its
388 samples, 201 mapped to inlined SendResources and 60 of those
mapped to the loop constructing the occupancy mask. The earlier tracked
slot trial already tested eliminating this loop without establishing
a whole-frame win. The sample counts alone give no reason to enable it.

The region reader now recognizes private reg_sub and local_sub
definitions. With `--addr2line /usr/bin/llvm-addr2line` the inline
stack for PC 0x11237B4 includes both local_sub_0022FF77 and its caller
reg_sub_002301A9. The SDK symbolizer paired the caller with the leaf
line. The analysis uses the outer generated frame, so the cost assigned
to a call can include an inlined leaf. 93 logged function addresses
matched the ELF. There were 488 samples without a usable source line.

The conservative register analysis assigned 4,715 samples to guest
address-space memory, 1,748 to guest register context (11.47%), 708
to host stack memory (4.64%) and 1,328 to unresolved generated memory.
Of 1,124 direct general-purpose register samples, 397 touched ESP.
Of 341 direct XMM samples, 322 occurred at calls and returns. These
are observed access costs and include work needed to preserve guest
state. See `translation.md`, `ctxsplit.txt` and `send.py` in the same
directory. The nine complete timing windows during sampling covered
935 frames, averaging 18.53 ms game CPU and 18.64 ms GPU.

### Isolating ARM64 frame pointer omission

The earlier trial also moved indirect calls out of line. This time only
the 14 generated hot partitions changed, with `-fomit-frame-pointer
-momit-leaf-frame-pointer` appended to the Clang command. Their input
sources and all 129 other generated objects matched the combined build.
Disassembly counted 464,747 instructions before and 461,743 after.
The 752 moves from SP to X29 disappeared. Memory operands based on SP
or X29 decreased from 13,727 to 12,907. X29 can be a general-purpose
register after omission, so this is not a precise count of stack accesses.
See `out/goal720/nofp/compare.py`.

Both Lite runs below used fixed 1280×720 and 4× filtering with the
sampler off at 1020/460.8/1600 MHz. The repeat used the same binary as
the profile. The earlier profiling run verified the temporary NRO hash
but failed to remove it at exit. The repeat successfully removed it and
the host confirmed absence.

| Frame pointers | Frames | FPS | Game CPU ms | GPU ms | Over 17.5 ms |
| --- | ---: | ---: | ---: | ---: | ---: |
| Retained, repeat | 1,857 | 51.07 | 18.764 | 18.704 | 1,850 |
| Omitted in hot code | 1,867 | 51.43 | 18.670 | 18.720 | 1,860 |

Both windows had zero shader compilations and about 650 draws/frame.
The earlier identical baseline measured 51.92 and 51.77 FPS. A 0.36 FPS
difference between these two launches is inside that observed baseline
range. The trial also compromises frame-pointer unwinding, so normal
builds retain frame pointers. See `out/goal720/verify-mixbase.py` and
`verify-nofp.py`. The console returned to the loader, the final temporary
NRO was removed and the shared Lite lock was released.

## Interprocedural register allocation

A diagnostic combined all 14 hot partitions into one translation unit,
made the 742 private ESP entries static and enabled LLVM interprocedural
register allocation (`-mllvm -enable-ipra`). Public entries and native
overrides kept their original linkage. Each partition retained its own
indirect caches and local helpers. This preserves incoming SIMD register
dependencies without making a general guest calling-convention assumption.

Reversing the source changes reproduced the originals. All 30,600 guest
bindings matched the baseline in symbol type and alias relationship.
The other 129 generated objects matched. QEMU ran 20,000 randomized
comparisons each for 00011674 and 00051CF6 using the actual ARM64 objects
and public entry wrappers. Both matched baseline guest context and the
memory ranges checked by those two tests. See
`out/goal720/ipra/{gen.py,validate.py,test.sh,compare.py}`.

Static instructions fell from 464,747 to 462,405, and SP/X29-based
memory instructions from 13,727 to 12,697. Weighting stores before
the first branch of each private function by the earlier direct call
counts gave 93,983 versus 89,602 stores/frame for Presents 1200–1400
and 93,248 versus 88,866 for 1850–2050. This estimate covers direct
private calls only, excludes later blocks and does not count dynamic
hardware events. See `entry.py` and `entry.log`.

The Lite measured 51.37 FPS, 18.625 ms game CPU and 18.636 ms GPU over
1,870 frames at 27.569–63.975 s. Of these, 1,861 exceeded 17.5 ms.
The launch kept fixed 1280×720, 4× filtering and 1020/460.8/1600 MHz,
with zero shader compilations over the window. This result is inside
the 51.07–51.92 FPS range observed with the unchanged NRO. The compiler
experiment remains separate. See `out/goal720/verify-ipra.py`.

### Allocation fast path

The largest remaining contributor to that entry-store estimate was
0008B919. In the two earlier 200-frame windows there were 408,887
and 406,175 direct private calls to it. Its call to 00056DD5 ran just
3,600 times in each window. A separate trial started from the original
combined build and outlined the refill into a cold function. The caller
passes the current guest stack pointer, ESI and EDI. The cold function
executes the original refill, guest pops, context writeback and return.
The ordinary path still reads the guest stack for ESI and EDI because
guest writes may alias the saved values.

The common ARM64 route dropped from 33 to 25 instructions, including
removal of two paired stack stores and two paired loads. The slow path
now uses a tail branch. QEMU compared the compiled functions over
20,000 randomized cases including stack aliases, unaligned guest
stacks and wrapping sizes. The full context, returned stack pointer
and 4 KiB of guest memory matched. Both used the same refill stub.
See `out/goal720/tailalloc/{gen.py,test.sh}`.

The original host receiver exited with status 143 at 13.039 s, before
the gameplay window. A check under the shared lock confirmed return to
the loader and absence of the temporary NRO. The repeat of the same
binary ran at fixed 1280×720 and 4× filtering with 1020/460.8/1600 MHz.
It averaged 50.85 FPS, 18.823 ms game CPU and 18.932 ms GPU over
1,849 frames at 27.490–63.849 s, with no shader compilations.
The shorter routine did not improve the frame measurements. It remains
a diagnostic. See `out/goal720/verify-allocrepeat.py`.

## Rotation matrix trigonometry

The optimized-build profile recorded 116 inclusive samples for 00057A29
and 43 self samples. The generated function
implements three x87 FSINCOS operations, each using separate double
precision sine and cosine calls. The trial caches exact pairs by all
64 bits of the input in a 256-entry per-thread table. Zero bypasses
the table and retains the sine's sign. Non-finite values and nonzero
ARM64 FPCR modes take the library path for nonzero inputs. The guest
x87 status update remains in place. The slot accessor was compiled
with devkitA64 GCC and `-mtp=soft` for Switch thread-local storage.

An ARM64 QEMU test ran 50,000 comparisons of the generated rotation
function against the original. It checked the guest context, returned
ESP and 2 KiB of memory with repeated and randomized angles, overlapping
input/output, randomized scale bits, unaligned guest stacks and both
MXCSR flush settings. Host floating-point exception flags and errno are
outside this comparison. The table uses 6 KiB per thread. The timed
objects matched the QEMU inputs after accounting for symbol renaming.
See `out/goal720/trig/{gen.py,slots.cpp,test.sh}` and
`out/goal720/trigab/{check.py,report.py}`.

The Lite alternated original, cached, cached and original on Presents
1100–2999 in Lighthouse. The timer around the whole function includes
preemption and timing overhead. All 475 groups were complete.

| Version | Calls | Mean µs/frame | Median µs/frame | P90 µs/frame |
| --- | ---: | ---: | ---: | ---: |
| Original | 309,955 | 179.76 | 177.29 | 190.77 |
| Cached | 309,922 | 148.99 | 147.19 | 159.21 |

The cached path saved 30.78 µs/frame and won 466 groups. Among the 377
groups with equal calls in all four frames it saved 30.95 µs/frame and
won 372. The local saving corresponds to about 1.7% of the 1.79 ms
game CPU gap in the best original combined run.

The separate run with the cache always enabled and no timing wrapper
measured 51.39 FPS over 1,868 frames, 26.722–63.069 s. Game CPU averaged
18.725 ms and GPU 18.498 ms, with 1,860 frames over 17.5 ms. Both Lite
tests used fixed 1280×720, 4× filtering and 1020/460.8/1600 MHz. No
shaders compiled during the standalone window. The local saving did not
produce a demonstrated whole-frame improvement. The cache remains
experimental. See `out/goal720/verify-trig.py`.

### Shared work under object dispatch

The optimized-build stacks show that two object paths share much of
their downstream work. The following counts are inclusive and overlap.
See `out/goal720/mixprof/branches.py`.

| Object path | All samples | Through 0027363C | Through 00278534 | Through 00269BD9 |
| --- | ---: | ---: | ---: | ---: |
| 0019D5D1 | 2,943 | 1,155 | 633 | 1,045 |
| 001B87CB | 1,199 | 504 | 205 | 416 |

The earlier Ghidra export of 00278534 shows it writing deferred state,
then choosing a virtual call or a direct call to 0027C3A1 or 0027C4C2.
It accounts for only 20 self samples out of 960 inclusive. Any attempt
to reduce the shared work should measure its callees and draw counts
while checking those deferred writes.

## Joining object and material visits to GPU counters

The combined build with 17 instrumented guest functions recorded
4,560 scope and draw events at Present 1300 and 4,728 at 1600.
Every scope balanced. The game draw ordinals, primitive types, starts
and counts matched all 640 and 660 GPU records respectively. Each draw
also had shader, geometry, target, blend and stencil data. Logging and
GPU counter commands perturb frame time. The inclusive visit timings
below include instrumentation and any preemption.

| Present | Path | Calls | Draws | Calls with draws but zero clipper output throughout | Draws in those calls | Inclusive time in those calls |
| --- | --- | ---: | ---: | ---: | ---: | ---: |
| 1300 | 0027363C | 77 | 330 | 21 | 81 | 561 µs |
| 1600 | 0027363C | 80 | 334 | 24 | 85 | 640 µs |
| 1300 | 00278534 | 208 | 207 | 41 | 41 | 249 µs |
| 1600 | 00278534 | 213 | 212 | 42 | 42 | 280 µs |

For 0027363C, a further 22 calls containing 71 draws per capture
produced no fragment shader invocations despite nonzero clipper output.
Those calls need separate analysis of depth and stencil writes.
At 1300 the 001B87CB path issued 151 draws. Five of its 33 visits
accounted for 123 draws and 1.107 ms. The same five-visit count and
123 draws recurred at 1600. See `out/goal720/sharedpass/{analyze.py,
groups.py,detail.py}` and the read-only Ghidra exports under
`sharedpass/ghidra/` and `sharedpass/sections/`.

### Geometry available before material dispatch

Read-only Ghidra export 0019651E and the generated code for 001A1B95
both dispatch through virtual slot 0x48. The descriptor at offset
0x1C points to the section. The 16-bit start and primitive count
come from section offsets 0x10 and 0x0E for 004D2C34, or 0x02 and
0x12 for 004D3D10. The draw helper 00269BD9 flushes pending state
before constructing the index address and vertex count.

A second Lite capture compared the game-thread state at 001C53EE and
001C5809 entry with the corresponding Draw. All 644 and 660 draws were
reconciled at Presents 1300 and 1600. For static meshes, constants
104–107 matched byte for byte on all 319 and 325 draws under those two
paths. Only 77 and 81 of those draws matched the currently bound first
stream, stride, base vertex and data address. The same counts matched
the predicted index address using the current binding. Using the last
bound buffer to cull a new section would be incorrect. See
`out/goal720/sectiondata/compare.py` and `report`.

### Testing pending streams on the game thread

The next diagnostic read the pending stream at device offset 0x5B50,
stride at 0x5B54, index buffer at 0x5B90 and base vertex at 0x5BE0.
All 319 and 325 static draws matched their predicted stream, index
address, primitive, count and transform. A conservative common side
plane test used the indexed positions and constants 104–107. It stopped
as soon as the vertices no longer shared an outside plane. No work was
skipped in this capture.

| Present | Static material calls | Index tests | Predicted skips | Draws covered | Inclusive time |
| --- | ---: | ---: | ---: | ---: | ---: |
| 1300 | 177 | 11,721 | 29 | 52 | 447 µs |
| 1600 | 183 | 14,699 | 35 | 58 | 436 µs |

Every predicted skip had zero clipper output, fragment invocations
and passed samples. All came from return site 0019DED5 with a 28-byte
stride and primitive 5 or 6. The timings include probe costs. The two
frames contain seven vertex shader keys among the predicted skips and
cannot establish that every shader uses this transform or that later
calls are independent of material state. See the Lite capture under
`out/goal720/sectionclip/` and its `check.py` and `report`.

### Timing early material rejection

A private build tested rejection at entry to 001C53EE and 001C5809
for that static return site and descriptor. Both runs used fixed
1280×720, 4× filtering and 1020/460.8/1600 MHz in Lighthouse with
zero shader compilations.

| Build | Frames | FPS | Game CPU ms | GPU ms | Render CPU ms | Draws/frame |
| --- | ---: | ---: | ---: | ---: | ---: | ---: |
| Combined | 1,886 | 51.916 | 18.455 | 18.636 | 11.127 | 649.89 |
| Early rejection | 1,811 | 49.704 | 19.432 | 18.643 | 10.041 | 595.38 |

The extra work on the game thread outweighed the benefit of issuing
54.5 fewer draws per frame. GPU time was essentially unchanged. The
screenshots show similar framing. The trial stays outside the normal
build. See `out/goal720/verify-sectionfast.py`, `sectionfast/setup.py`
and `sectionfast-check.json`.

### Cached section bounds

The 0019D5D1 loop advances by 24 bytes per section. The inspected
record carries material, flags and geometry fields. No separate section
bounds were identified. A second private build computed an axis-aligned
box on first use and cached it by section slot, physical stream address,
index address, base vertex and count. It checked the maximum over the
box for each side plane at both W scales (1.005 and 0.995).

In 1,891 frames the Lite averaged 51.996 FPS at fixed 1280×720 and 4×
filtering with 1020/460.8/1600 MHz clocks. There were 610.83 draws per
frame, 18.519 ms game CPU, 18.581 ms GPU and 10.200 ms render CPU.
Of these frames, 1,882 exceeded 17.5 ms. Caching recovered the loss
from scanning individual vertices but showed no convincing improvement
over the combined build. In-place vertex or index edits could invalidate
cached bounds, so this stays a timing experiment. See
`out/goal720/verify-sectionbox.py` and `sectionbox/setup.py`.

### Actor list prefetch

The Ghidra export of 00238C00 and instructions 00238C41–00238C65
show an actor pointer array with a count saved at EBP−0x24 and a byte
offset in EAX. A private build prefetched offsets 0x28, 0xBC and 0xDC
of the actor eight slots ahead within that count. At the same clocks,
fixed resolution and filtering as the cached bounds trial, 1,860 frames
averaged 51.218 FPS, 18.778 ms game CPU, 18.735 ms GPU and 11.308 ms
render CPU. No shaders compiled. This separate launch gave no evidence
of savings over the combined build. The prefetch stays disabled. See
`out/goal720/actorpf/setup.py` and `out/goal720/verify-actorpf.py`.

### Consecutive additive lighting draws

At Presents 1300 and 1600 the two shader keys 8777EC485C3EFC9D and
CAB189A6732D1D69 each occurred in consecutive lighting draws. Testing
for an equal shader key, primitive and count, geometry hash, destination
alpha additive blending, equal depth comparison and matching logged
state except texture 0 yielded 25 candidate pairs in each capture.
Of those, 21 had different fragment invocation counts in each frame.
For example, draws 428 and 429 at 1300 both processed 88 vertices with
51 clipper outputs, but shaded 6 and 694 fragments. The other four
pairs in each frame had equal counts, which cannot establish identical
coverage or equivalent blending. No draws were merged. See
`out/goal720/sectionclip/pairs.py`.

## Cost of lighting the three blended draws

A diagnostic kept the base texture, vertex colors, original alpha,
geometry, depth, stencil and blending for the three 40-vertex draws
using E14AF2BC3922D554. It replaced the normal map, cube lookup and
lighting math with a constant multiplier of 1.5 on base RGB times
vertex RGB. This changes lighting. It measures the opportunity in the
whole lighting calculation and cannot isolate one texture fetch.

The Lite alternated original and diagnostic twice, returning to original.
All five retained windows ran Lighthouse at fixed 1280×720, 4× filtering
and 1020/460.8/1600 MHz with zero shader compilations.

| Mode | Frames | FPS | Game CPU ms | GPU ms | Frames over 17.5 ms |
| --- | ---: | ---: | ---: | ---: | ---: |
| Original | 1,555 | 51.334 | 18.694 | 18.637 | 1,544 |
| Constant | 931 | 51.006 | 18.862 | 17.150 | 924 |

Inside these windows, 36 sampled original frames and 21 diagnostic
frames each had three draws with equal fragment and passing sample
counts. Original cost ranged from 0.681 to 0.684 ms per million
fragments across the three intervals. The two diagnostic intervals
cost 0.392 and 0.405 ms per million. The screenshot was taken after
the second retained diagnostic interval. The whole-frame GPU saving
of 1.487 ms still left GPU time above budget and the game thread
limited throughput. The normal renderer retains both lighting lookups.
See `out/goal720/litfloor/{gen.py,analysis.py,validate.py,mission.log}`.

## Direct call counts and code placement after inlining

The first 200-frame direct-call capture supplied weights for clustering
the optimized build's guest text sections. Sampled adjacency supplied
additional edges and self samples contributed to cluster ordering.
A separate link placed 1,663 selected sections after startup. All
identified guest text sections retained their sizes and the link used
the same generated object files. The top 100 guest functions by self
samples spanned 149 distinct 4 KiB pages by whole-function range, up
from 114. This placement trades density for shorter distances between
frequent callers and callees.

The second capture had 58,242 non-inlined direct calls per frame with
distinct, mapped caller and callee functions. All of these pairs matched
ARM64 CALL26 relocations in the hot objects. For multiple calls from
one function to the same target, the lower bound counts only pairs
where every matching instruction shares a page with the target entry.
The upper bound counts pairs with at least one such instruction.

| Layout | Same 4 KiB page | Same 64 KiB page |
| --- | ---: | ---: |
| Combined | 3.06–4.60% | 9.23–9.32% |
| Reordered | 42.79–47.85% | 61.07–62.48% |

These are address relationships weighted by call counts. They do not
measure instruction cache or TLB misses. See the linker script,
`order.py`, `verify.py` and `placement.log` in `out/goal720/ordercalls/`.

The reordered Lite launch at 1020/460.8/1600 MHz averaged 51.847 FPS
over 1,883 frames (27.609–63.928 s) with fixed 1280×720, 4× filtering
and no shader compilations. Game CPU took 18.505 ms and GPU time was
18.590 ms. Of those frames, 1,872 exceeded 17.5 ms. The combined build
averaged 51.916 FPS with 18.455 ms game CPU and 18.636 ms GPU in its
separate launch. The results show no measurable advantage for this
link order. See `out/goal720/verify-ordercalls.py` and
`out/goal720/ordercalls-check.json`. The normal build is unchanged.

## Depth results before lighting setup

At Present 1300 the 55 empty static and 12 empty skinned visits under
0019D5D1 and 001B87CB used only 159 µs combined in the instrumented
capture. The larger cost was a repeated traversal after depth writes.
At Presents 1300 and 1600, 31 static and six skinned visits per frame
issued 105 draws using equal-depth comparisons after matching geometry
and depth target hashes had produced zero passing samples on their
first depth writes. These repeat visits occupied 1.048 and 1.125 ms
including probe costs. See `out/goal720/sharedpass/visibility.py`.

A six-frame Lite capture recorded the static actor and mesh, hashes
of the object and view matrices, and three words at offsets 0x4C,
0x50 and 0x54 of the render interface. The (1,1,0) mode wrote depth.
Mode (1,8,1) also wrote depth, including for objects failing the
earlier test, so it remains active. Modes (1,8,2) and (1,0,0) included
the later equal-depth passes. The second mode sometimes issued depth
writes as well. A mode alone cannot identify safe work to omit.

For a replay, the first pass had to use FB2522EAE6011302, depth writes,
LEQUAL and no active sample count query, and every draw in the visit
had to pass zero samples. Matching the same actor, mesh and matrix
hashes in both previous captures identified 28 visits and 64 draws per
frame at Presents 1600, 1700 and 1800. All used equal depth and had
zero passing samples. The visits took 623, 608 and 604 µs respectively.
The frames were 100 Presents apart. These observations cannot rule out
a moving occluder, changes to mesh data or state used by later draws.
The first three depth draws changed geometry hashes even with the
same view hash. See `out/goal720/occtag/{replay.py,depth.py,verified}`.

### Timing two previous depth checks

A private build recorded the sample counter around selected depth draws
once every 16 frames. After the slot fence, the render thread reported
the draw ordinal, primitive, start, count and zero-sample result. The
game thread checked those fields against the draw records for that
frame. Eight frames after each probe it refreshed a list of meshes
for which every tagged depth draw returned zero samples. Matching the
two most recent lists and current object and camera hashes allowed
the two later modes to take the existing 0019DF84 return path. Depth
and (1,8,1) visits continued to execute. The GPU counters and result
processing ran in both modes.

The 105-second Lighthouse run alternated skipping on and off twice,
ending off. The Lite ran fixed 1280×720 and 4× filtering with handheld
clocks 1020/460.8/1600 MHz and no shader compilation in the measured
windows. Each mode's aggregate uses total frames divided by elapsed
time and frame-weighted timings.

| Skip | Frames | FPS | Game CPU ms | GPU ms | Render CPU ms | Capture ms | Draws |
| --- | ---: | ---: | ---: | ---: | ---: | ---: | ---: |
| Off | 1,652 | 51.138 | 18.788 | 18.496 | 11.082 | 1.279 | 650.92 |
| On | 1,053 | 52.198 | 18.176 | 18.523 | 10.138 | 1.164 | 588.07 |

The two enabled intervals averaged 18.176 ms each on the game thread
and 52.45 and 51.94 FPS. Seven of eight complete 120-frame reports
inside those intervals showed 28 omitted visits per frame, the other
22.4. The reduction of 0.612 ms on the game thread did not improve
GPU time. Of the 1,053 frames with skipping on, 1,046 exceeded 17.5 ms.
The disabled intervals include feedback overhead, so these numbers
cannot establish the net gain over a build without counters. See
`out/goal720/occpair/{hook.inc,setup.py,verify.py,alternating.json}`.

This diagnostic is excluded from the normal build. Previous visibility
can become stale even with a stationary camera. A moving or disappearing
occluder, changes to depth or stencil state, or an in-place geometry edit
could expose a skipped object. Object setup also changes subsequent
renderer state. The captured still is insufficient to validate motion
or transitions.

### Depth history with the two-tap glow cap

The same binary (SHA-256
`959a3d6da2925b59980dfb5700f58352f1623c3de25f811afa4d034a55860a3d`)
ran another five windows with CT_GLOW_TAPS=2 at fixed 1280×720. The
filter changes glow sampling. The other test settings stayed unchanged.

| Skip | Frames | FPS | Game CPU ms | GPU ms | Render CPU ms | Capture ms | Draws |
| --- | ---: | ---: | ---: | ---: | ---: | ---: | ---: |
| Off | 1,662 | 51.448 | 18.846 | 17.738 | 11.147 | 1.288 | 650.43 |
| On | 1,070 | 52.861 | 18.229 | 17.650 | 10.193 | 1.171 | 588.40 |

The individual enabled windows averaged 52.77 and 52.95 FPS. The
0.617 ms game-thread saving closely tracked the first run. With the
lighter glow filter the GPU wait during skipping was 0.095 ms, down
from 0.388 ms in the previous launch. Of 1,070 frames, 1,062 exceeded
17.5 ms. Median reporting-window p50 and p90 were 18.675 and 19.405 ms.
At 52.861 FPS the mean interval still needs to fall by 2.25 ms for 60.
The concurrent game CPU and GPU workloads exceed 16.67 ms by 1.56
and 0.98 ms. Neither experimental change is enabled by default.
See `out/goal720/occglow/{verify.py,compare.py,alternating.json}`.

### Checking depth history during turns

A diagnostic kept all the draws that depth history would have skipped.
The Lite script turned the camera eight times from the starting location,
with pauses between turns. Two sample reports surrounded each candidate
draw. The game and render threads matched frames and draw ordinals and
checked a signature of primitive, start and count. Aggregate candidate
counts reconciled on all 4,584 frames from Present 1150 to 5733. The last
ten frames of the log were excluded to allow for pending reports.

| Rule | Candidate draws | Draws with passing samples | Passing samples |
| --- | ---: | ---: | ---: |
| Two previous checks including view hash | 38,334 | 0 | 0 |
| Extra draws if view hash ignored | 67,533 | 8,279 | 305,516,901 |

The stricter rule marked 14,654 visits across 1,851 frames. No marked
draw had enabled depth writes, a depth function other than equal, an
active guest sample query or a possible stencil write on test failure.
It identified no work on the 2,014 frames whose last observed view
hash differed from the preceding frame. Even on frames with unchanged
hash since the preceding frame, 26 of the additional draws under the
looser rule passed samples. The two previous checks can still describe
an earlier view during a pause. The first marked visit after the final
long turn came 83 frames into a 1,601-frame hold.

The test checks sample counts with all candidate draws enabled.
It cannot establish that omitting guest state changes is safe, or
cover other scenes or independent occluder motion. The extra counters
and logging preclude FPS comparisons. See `out/goal720/occpan/`,
including `gen.py`, `pan.pad`, `report.py`, `holds.py` and `report`.

## Lighthouse camera route at native 720p

The combined benchmark executable ran the same eight turns without
depth history or the lighter glow filter. The first 36,036,608 bytes
of the NRO through the end of the executable matched the original
`leafmix` NRO byte for byte. Only the embedded input script changed.
The Lite confirmed 1280×720 rendering and display, 4× filtering and
1020/460.8/1600 MHz. Measurements use complete reporting intervals.
The route includes pauses between turns. Two subintervals illustrate
the range within the route.

| Seconds | View | Frames | FPS | Game CPU ms | GPU ms | Draws/frame | Over 17.5 ms |
| --- | --- | ---: | ---: | ---: | ---: | ---: | ---: |
| 26.872–30.932 | Opening | 205 | 50.48 | 18.94 | 18.82 | 650 | 203 |
| 32.955–77.386 | Camera route | 2,468 | 55.55 | 17.39 | 14.13 | 546 | 1,006 |
| 36.991–39.025 | Heaviest interval | 92 | 45.24 | 21.58 | 18.12 | 898 | 91 |
| 47.107–53.151 | Light interval | 365 | 60.40 | 15.90 | 12.56 | 419 | 21 |
| 81.418–105.623 | Final hold | 1,444 | 59.65 | 16.25 | 13.19 | 513 | 75 |

The short 60.40 FPS interval measures game throughput from service
frame and wall counters. It does not imply a display rate above 60 Hz
or consistent pacing. Both the heaviest and lightest intervals had
zero shader creations. Two route windows created seven shaders across
204 frames. In the remaining 20 windows covering 2,264 frames, game
CPU exceeded 16.67 ms in 12 windows. The GPU exceeded budget in only
one of those 12. Draw count correlated with game CPU time (Pearson
r = 0.979) and less strongly with GPU time (r = 0.618). Counts change
with the visible objects and their shading, so this cannot isolate the
cost of one draw. The heaviest interval needs 4.91 ms less game CPU
and 1.45 ms less GPU time to meet the average budget. See
`out/goal720/panbase/{report.py,fit.py,report,stats.json}` and
`out/goal720/occpan/pan.pad`.

## Holding the view after the first turn

The Lite replayed the first 250-frame right turn and then held that
view. The resulting draw counts are close to the heavy route interval
and differ between launches. This is a separate measurement. The
instrumented capture matched every game-thread draw to its GPU ordinal
and checked primitive, start and count for all five Presents. Visit
times include tracking overhead and preemption.

| Present | Draws | Static visits | Static draws | Static ms | Skinned visits | Skinned draws | Skinned ms |
| --- | ---: | ---: | ---: | ---: | ---: | ---: | ---: |
| 1300 | 646 | 216 | 343 | 3.813 | 33 | 151 | 1.666 |
| 1700 | 850 | 263 | 454 | 4.929 | 77 | 241 | 2.510 |
| 1900 | 852 | 263 | 454 | 5.084 | 77 | 241 | 2.387 |
| 2100 | 848 | 263 | 454 | 5.071 | 77 | 241 | 2.626 |
| 2300 | 848 | 263 | 454 | 4.907 | 77 | 241 | 2.413 |

The static and skinned paths together accounted for 201 of the
202–206 additional draws. The view matrix from the first static
visit still changed after the stick was released. At Presents
1800–2099 there were five distinct matrices, differing only in
translation by at most 0.0004883. At 2100–2399 there was one.

Ten skinned mesh receivers had no passing samples across all four
heavy captures. In each capture they accounted for 44 visits and
76 draws, including ten LEQUAL depth draws with shader A9177FFAEAF6635D
and 66 later equal-depth draws. All 76 had nonzero clipper output.
Their visits occupied 0.764–0.915 ms per capture, including depth work.
These counts explain why broadening frustum tests alone would miss
this work. See `out/goal720/heavyview/{report.py,actors.py,common.py}`.

### Timing static and skinned depth history

The next diagnostic extended the two-probe test to 001B87CB from
0020ECA6 and included A9177FFAEAF6635D among the depth shaders. It
kept the depth visits and tried early returns for the two later modes.
Ghidra and the translated return at 001B95F2 show seven stack arguments
and 28 bytes of callee cleanup. The guest also performs animation,
temporary buffer and state management inside this path. No assumption
of equivalence is made for those effects.

The first host receiver stopped after 53.732 seconds before the first
enabled interval. Its data is excluded. The Lite returned to the loader
and removed the temporary file. The retry used the identical binary,
SHA-256 `b223bea2e46fa7088cc5312ac00608449380825210b2a740b2478227e792235d`.
The camera held after the first turn. This launch averaged 914 draws
with skipping off. The comparison uses only the five alternating
windows in that launch, with the original glow, fixed 1280×720, 4×
filtering and 1020/460.8/1600 MHz. No shaders compiled in those windows.

| Skip | Frames | FPS | Game CPU ms | GPU ms | Render CPU ms | Capture ms | Draws |
| --- | ---: | ---: | ---: | ---: | ---: | ---: | ---: |
| Off | 1,264 | 44.643 | 21.764 | 18.177 | 15.167 | 1.736 | 913.85 |
| On | 961 | 47.537 | 20.398 | 17.667 | 12.686 | 1.472 | 757.10 |

All six complete 120-frame reports inside the enabled intervals counted
32 static and 20 skinned visits omitted per frame. The aggregate savings
were 1.365 ms of game CPU and 0.510 ms of GPU time. Of the 961 frames
with skips enabled, 957 exceeded 17.5 ms. The two paths were toggled
together, so the timings cannot separate their contributions. The
screenshot near 101 seconds may affect the second enabled interval.
The counter overhead was present in both modes. See
`out/goal720/heavyskip/setup.py` and `hsretry/{verify.py,details.py,mission.log}`.

### Checking the extended prediction without skipping

A separate diagnostic applied the static and skinned predicates while
continuing to run the original guest functions. Each flagged draw had
a GPU sample counter before and after submission. The game and render
threads reconciled the predicted draw counts using frame number, draw
ordinal and a signature of primitive, start and count. The check also
flagged enabled depth writes, missing or disabled depth tests, non-equal
comparisons, guest sample counting and stencil writes on test failure.

The eight-turn route accounted for 4,666 frames at Presents 1150–5815.
All 86,482 static and 5,022 skinned candidate draws passed zero samples
and had none of the flagged states. No candidate occurred in the 2,061
frames where the last observed view hash changed from the previous
frame. The route produced no candidates in the short hold immediately
following the first turn. This required a second test with a longer
hold. See `out/goal720/skinpan/{gen.py,verify.py,report}`.

### Skinned prediction fails the longer hold

The second diagnostic used the same 36,040,704 executable bytes as
the camera route. Its script stopped after the first turn. A host
receiver interruption at 25.525 seconds preceded that turn. After
verifying return to the loader and cleanup, the retry ran the same
binary for 68 seconds and recorded all four input events. Presents
1150–3066 reconciled across both threads. All candidate draws executed.

| Prediction | Candidates | Draws with passing samples | Passing samples | Frames with failures |
| --- | ---: | ---: | ---: | ---: |
| Static | 142,793 | 0 | 0 | 0 |
| Skinned | 80,068 | 612 | 15,560 | 153 |

The last observed view hash stayed constant for all 1,167 frames
from Present 1900 through 3066. Every failure fell in this interval.
For 778 frames with 66 skinned candidates each, all candidates failed
the GPU tests as predicted. Of the 275 frames with 70 candidates,
94 had passing samples, as did 59 of 64 frames with 74 candidates.
The counts cannot identify individual actors. Inferring a safe
shader or mesh subset from draw counts would require further evidence.

**Reject the combined early return.** The 47.537 FPS measurement
includes a rule that can remove visible contributions. The unchanged
camera and actor-transform checks do not cover changes to animation
or visibility. The static rule passed the sample check in these
captures but still lacks validation for subsequent guest state and
moving occluders. Neither rule was added to the normal build.
See `out/goal720/holdretry/{hold.py,report,mission.log}`.

### Matching lighting failures to the current depth pass

The Lite repeated the single turn with all draws enabled. For each
skinned candidate, the diagnostic matched its mesh receiver to one
depth draw in the same frame and one in each of the two historical
probe frames. At Present f, the most recent probe was the multiple
of 16 at or before f − 8. Both historical draws had zero passing
samples in every match. The GPU counters reconciled with the draw
counts and sample totals from Presents 1700–2495. The first pair
of historical probes became available at 1736.

| Depth pixel shader | Lighting candidates | Current depth passed (by candidate) | Lighting passed |
| --- | ---: | ---: | ---: |
| FB2522EAE6011302 | 1,792 | 1,672 | 620 |
| A9177FFAEAF6635D | 42,768 | 0 | 0 |

All 620 failures (9,220 samples) came from three receivers. All had
passing samples in the current depth pass. The hash of constants
104–107, available indices and the position buffer stayed unchanged
across the three depth draws. The first diagnostic also hashed
constants 0–103, which remained unchanged for 588 failures. Inspection
of vertex shader 71A217817B380F6B showed that this range misses the
bone transforms. It scales vertex indices using constant 131 and
reads rows starting at 132 plus a dynamic offset.

Requiring a third consecutive zero probe in a replay of these data
removed all 1,792 candidates for the first shader. A longer history
can still miss the first visible frame. The current depth result is
useful as a reference here, but the game thread makes its decision
before receiving that result. See out/goal720/skintrace/ for gen.py,
check.py, history.py, the exported vertex programs and mission.log.

A second 82-second Lite run hashed constants 131–191. At Presents
1700–2522 the same matching procedure found 41,836 candidates. The
range changed across the depth history for every candidate. Requiring
an exact match would therefore save zero draws. The range can include
rows unused by a mesh. These data cannot isolate which bones moved.
There were 256 candidates with passing current depth samples and
none with passing lighting samples. This run did not reproduce the
earlier lighting failures. Neither test skipped any work. The Lite
returned to the loader and the temporary NRO was removed. See
`out/goal720/skinref/{gen.py,history.py,report,mission.log}`.

At 1020/460.8/1600 MHz the light view reaches 60 FPS throughput.
A steady 60 FPS in the heaviest measured route interval requires
roughly 23% less game CPU time and 8% less GPU time at the same
resolution. Those budgets overlap. Lowering GPU cost alone cannot
close the gap. Prioritize reducing repeated object and material
setup on the game thread while preserving each draw's state.

## Game thread in the heavy view

The single-turn input script ran against the same 36,036,608 executable
bytes used for the opening profile. On the Lite, 15,269 samples in
4,481 distinct paths reconciled with the per-PC, self and inclusive
counts. The first export completed at 45.892 s and the second snapshot
was at 65.936 s. The two ten-second intervals recorded 7,640 and
7,628 samples without pause, context or resume failures. One sample
came from the preceding export interval.

| Run | Complete frames | Wall ms/frame | Game CPU ms/frame | GPU ms/frame |
| --- | ---: | ---: | ---: | ---: |
| Opening, sampled | 935 | 19.34 | 18.53 | 18.64 |
| First turn held, sampled | 812 | 22.33 | 21.61 | 17.76 |
| First turn held, sampling off | 827 | 21.96 | 21.43 | 18.24 |

Each sample is assigned to the first matching row below. Shares are
multiplied by mean wall time per frame in complete reporting windows.
The estimates include waits and sampling noise.

| Stack contains | Opening ms | Heavy ms | Change ms |
| --- | ---: | ---: | ---: |
| Static mesh 0019D5D1 | 3.734 | 5.182 | +1.448 |
| Skinned mesh 001B87CB | 1.521 | 2.429 | +0.908 |
| Other object dispatch 0020E9A3 | 1.544 | 1.414 | −0.130 |
| Remaining scene rendering 00236EEB | 5.084 | 5.735 | +0.651 |
| Level tick 001F80D5 | 5.348 | 5.472 | +0.124 |
| Other | 2.111 | 2.095 | −0.016 |

The two mesh paths account for about 79% of the difference. They
include 1.009 ms in Threaded::SendState and 1.446 ms in 0027363C
outside the draw helper and submission paths in the heavy view.
Guest context accesses accounted for 1,747 samples (11.44%) across
the frame. Of these, 102 mapped to indirect call sites in the two
mesh functions, including 19 at 0019DE5A. The profiled target
001C541D clears AL and returns. Its generated caller still transfers
four XMM registers to and from the context around the dispatch.

The profiler launch left the temporary NRO in place. The repeat used
the identical file with sampling disabled and confirmed hash-matched
removal and return to the loader. It measured 45.534 FPS at 894.775
draws/frame with zero shader creations. Draw counts vary with launch,
so the difference between runs cannot isolate sampling overhead.
See `out/goal720/heavyprof/{report.sh,compare.py,meshcost.py,sites.py}`
and `out/goal720/heavybase/{report.py,hold.json}`.

### Testing a narrower register save on a guarded call

An experimental build moved 12 target comparisons ahead of the full
guest register save. On a hit it copied just the general registers
referenced by the inlined leaf, set last_icall and reloaded those
registers. The guest push and original fallback remain. At 0019DE5A
the linked ARM64 compares the target at 0x103273C and branches to
the fallback at 0x1032790 on a miss. A hit clears AL and stores
last_icall, EAX and ESP without the vector stores or reloads. The
static mesh function grew from 0x2BAC bytes to 0x2BE8 bytes.

The 12 sites had 128 heavy-view samples, including 98 on context
accesses, equivalent to about 0.14 ms/frame for those accesses.
This includes fallback work and necessary transfers. The following
Lite runs used the same four input events, 1280×720, 4× filtering,
1020/460.8/1600 MHz and no sampling. Neither hold compiled a shader.

| Build | Frames | Draws/frame | FPS | Game CPU ms | GPU ms | Over 17.5 ms |
| --- | ---: | ---: | ---: | ---: | ---: | ---: |
| Combined | 827 | 894.775 | 45.534 | 21.426 | 18.240 | 827 |
| Narrow save | 834 | 890.219 | 45.891 | 21.239 | 18.062 | 834 |

The second run used 0.187 ms less game CPU time, with 4.556 fewer
draws per frame and a similar reduction in GPU time. The differing
workload prevents assigning that gain to the change. Every measured
frame exceeded 17.5 ms. Keep this experiment outside the build until
a matched comparison and a check of guest register state justify it.
See `out/goal720/regguard/{gen.py,sites,coverage.py,report.py,hold.json}`
and the two ARM64 listings in the same directory.

## Vector scan of bound resource headers

The raw capture has to identify the guest headers read by every draw.
A Switch experiment scanned the four textures, four palettes and
16 vertex streams in groups of four using NEON. Interleaved strides
are discarded before testing the vertex buffer addresses. Each
nonzero address sets a distinct bit. Two scalar tests add the render
and depth targets. The capture reserves space once for all three
records, then uses the existing slot offsets to reread the active
addresses and snapshot their guest headers. This requires no extra
stores in binding calls and keeps the original command format.

An ARM64 differential test under QEMU matched 30,000 cases against
the scalar implementation. It compared all record bytes, resource
lookups, last-use entries, slot caches and verification data. Inputs
included empty and full sets, each slot alone, repeated pointers,
arbitrary strides, changing header contents and misaligned output.
See `out/goal720/slotvec/{gen.py,test.cpp,test.sh}`.

### Time inside SendResources

The Lite ran the single-turn script at 1280×720 with both functions
out of line. Each four-frame group ran scalar, vector, vector, scalar.
Hardware ticks include the timer overhead and any preemption. Presents
1800–3299 yielded 375 complete groups, of which 310 had identical call
counts across all four frames.

| Groups | Scalar calls | Vector calls | Scalar µs/frame | Vector µs/frame | Faster with vector |
| --- | ---: | ---: | ---: | ---: | ---: |
| All | 688,159 | 688,173 | 521.327 | 415.583 | 375/375 |
| Equal calls | 568,938 | 568,938 | 521.340 | 415.282 | 310/310 |

Mean saving at equal counts was 106.058 µs/frame. Average saving
normalized per call across all groups was 115.26 ns. These results
include the combined reservation change. See `out/goal720/slotvec/hold.py`.

### Whole-frame comparison in the same launch

Two separately compiled variants of SendState alternated every 420
Presents starting at 1800. Complete counters inside each interval
exclude the transitions. The Lite ran 1280×720 with 4× filtering and
1020/460.8/1600 MHz clocks. No shaders compiled in these windows.

| Scan | Windows | Frames | Draws/frame | Capture ms | Game CPU ms | Render CPU ms | GPU ms | FPS |
| --- | ---: | ---: | ---: | ---: | ---: | ---: | ---: | ---: |
| Scalar | 3 | 917 | 896.70 | 1.6630 | 21.4458 | 14.5181 | 18.0406 | 45.3927 |
| Vector | 2 | 643 | 896.86 | 1.5914 | 21.3960 | 14.5162 | 18.0174 | 45.3957 |

Both vector windows (1.5967 and 1.5875 ms) reduced capture time
compared with all three scalar windows (1.6675, 1.6633 and 1.6567 ms).
The mean saving of 0.0716 ms was 4.3% of capture time. Game CPU
time drifted down by 0.23 ms across the scalar windows. The measured
FPS difference is negligible. See `out/goal720/slotpair/{gen.py,
analysis.py,alternating.json}`.

The Switch raw capture now uses this scan and reservation. The
non-Switch path is unchanged. The integrated version passed the
30,000 ARM64 cases again. With CT_VERIFY_STATE=1, eight Lite reports
through 54.144 seconds showed zero differences across 1,129,794
state captures and 7,023,247 resource lookups. The script reached
all four input events. The temporary NRO was removed and the Lite
returned to the loader.

The normal-start build with PASS_ESP, MESH_CULL, INLINE_LEAVES and
GUARD_ICALLS enabled retained its dynamic resolution defaults. Its
14 hot objects and render_thread object matched the verification
build in ARM64 disassembly and relocations. See
`out/goal720/slotcheck/verify.py` and `out/goal720/slotpair/compare.sh`.

## GPU synchronization at fixed 720p

The first host receiver stopped after 21.373 seconds. The console
returned to the loader and removed the temporary file. The retry
used the identical binary, SHA-256
`0f99a2fe4cbddc5f6bcf68cd78689bc4ff660759685905f3f118fb7b9172bd9d`.
The Lite logged GPU spans from all 2,300 frames at 1100–3399. Each
completed frame carried its own mode, draw count and barrier counts
in its submission slot. GPU time is the sum of its submitted spans.
The test alternated full, fragment, fragment, full. Both paths
invalidate the image cache. Copy engine and blit hazards still
require full ordering. The feedback copies used the 3D engine.

The opening interval was 1152–1399, before the turn at 1409. The
hold was 1800–3399. Four-frame groups containing extra per-shader
timestamps were excluded. All runs used 4× filtering and actual
clocks of 1020/460.8/1600 MHz.

| View | Frames per mode | Draws full / fragment | Full GPU ms | Fragment GPU ms | Groups faster | Within 16.67 ms full / fragment |
| --- | ---: | ---: | ---: | ---: | ---: | ---: |
| Opening | 122 | 651.77 / 651.78 | 19.013 | 18.323 | 61/61 | 0 / 0 |
| Hold | 790 | 854.94 / 854.94 | 17.480 | 16.818 | 395/395 | 29 / 286 |

The first full frame after a fragment frame issued one additional
barrier. Restricting the comparison to frames whose preceding frame
used the same mode gave 19.045 vs 18.327 ms with 32 barriers each
in the opening and 17.472 vs 16.813 ms with 34 each during the hold.
See `out/goal720/fragpair/gen.py` and `out/goal720/fragretry/{report.py,report}`.

### Restricting fragment barriers to small color images

The glow passes use square BGRA8 targets of 256, 128, 64, 32 and 16
pixels per side. In a separate validation launch the renderer saved
the nine draws in the first sequence and seven in the second. It
read all five targets after each sequence, replayed it using fragment
barriers, read the results and replayed it with full barriers as a
control. At frames 1200 through 2700 in steps of 100, both replays
matched the original in every byte. The two sequences issued 13 and
six fragment barriers respectively on replay. The 16 captures included
camera motion. These readbacks are excluded from timing.

A second timed run limited fragment ordering to these five sizes and
BGRA8 format. Its host log ended at frame 2953 after 65.348 seconds.
The temporary NRO was gone and Sphaira visible at the scheduled exit.
The following figures cover only complete four-frame groups. Shader
timing groups are excluded as above. GPU times from different launches
can vary with scene composition. Compare modes within each row.

| View | Frames per mode | Draws full / restricted | Full GPU ms | Restricted GPU ms | Groups faster |
| --- | ---: | ---: | ---: | ---: | ---: |
| Opening | 122 | 651.22 / 651.20 | 17.982 | 17.643 | 60/61 |
| Hold | 568 | 909.57 / 909.56 | 18.116 | 17.788 | 266/284 |

The hold used 34 full barriers in the reference path and 16 full
plus 20 fragment barriers with the restriction. The two counts need
not sum to the same number because a fragment barrier only advances
the 3D epoch. The restricted path saved 0.328 ms per held frame.
Only three of its 568 GPU spans met the 16.67 ms budget.
See `out/goal720/fragcheck/{gen.py,report.py}` and
`out/goal720/fragmini/{gen.py,report.py,report}`.

Mode 3 is now the single-player default. Mode 0 restores full
ordering. The debug menu exposes both. The restriction checks image
format and dimensions, so other passes using these images can also
take this path. Depth images and full-size scene targets still use
full barriers. Modes 1 and 2 remain experimental.

The integrated Lite test started with mode 3, then replayed each
captured sequence in modes 0 and 3. Both comparisons matched all
11,173,888 BGRA8 bytes across 32 sequences. These checks cover
the final five target contents after each glow sequence in this
Lighthouse route. They do not establish equivalence for every
intermediate texture, vision mode or level. The console returned
to the loader, removed the temporary file and was released.

The normal-start NRO with all four combined recomp settings built
successfully with the usual dynamic resolution and g10 shader cache.
The validation NRO used fixed 720p, a scripted start, the source-hashed
g7 cache and the replay diagnostics. All 14 hot objects and the render
thread matched in disassembly and relocations. See
`out/goal720/fragverify/{gen.py,report.py,mission.log}` and
`out/goal720/fragmini/{compare.sh,normal2.log}`.

## Current-frame depth availability

Two private Lite builds tested when the game thread could first see a
completed GPU submission from the same frame. The first submitted a
list just after 32, 64, 96 or 128 draws and signaled a fence. The
second also submitted after draw 192 and every 128 draws thereafter
through 960. The game thread polled the fence with zero timeout at
16-draw intervals and again at Present. Both launches used the four
input events, 1280×720, 4× filtering, mode 3 and 1020/460.8/1600 MHz.
Neither build requested sample counts or omitted draws.

For each of 1,000 frames (1800–2799), the diagnostic counted static
and skinned visits to the two potential lighting modes after the game
thread observed completion. Each submission point ran for 250 frames.
Times are medians relative to the preceding game-thread Present.

| First batch | Single early submission, observed completion ms | Multiple submissions, observed completion ms | Multiple submissions, visits after completion / all |
| --- | ---: | ---: | ---: |
| 32 | 21.730 | 5.628 | 38,144 / 39,098 |
| 64 | 21.786 | 6.692 | 35,173 / 39,104 |
| 96 | 21.871 | 7.343 | 29,358 / 39,112 |
| 128 | 21.819 | 7.901 | 26,431 / 39,118 |

A single early submission delivered zero results before the 136,433
visits. The second launch observed completion before 129,106 of
156,432 visits. The two launches differed by 54 draws/frame, so
timing differences cannot isolate submission cost. Polling, logging
and counting also change timing. The second build averaged 43.13 FPS
during the hold. See `out/goal720/{earlyz,pipez}/gen.py` and
`out/goal720/pipez/compare.py`.

### Testing current-frame visibility against GPU samples

The next diagnostic queried the primary depth draws among the first
128 draws, then submitted them and signaled a fence. It also submitted
the later batches as above. The game thread polled every 16 draws.
After completion it matched actor, mesh, transform hash and view hash
within this frame. For every matching tagged draw it required a current
frame stamp, the expected draw signature, depth writes with LEQUAL,
one of the two depth pixel shaders and no active guest sample count.
Only when all such draws passed zero samples did it flag the later
visit. Each flagged draw still ran. GPU counters around those draws
checked whether the prediction held. Counts reconciled per frame
between the game and render threads.

| Script | Complete frames | Depth draws checked | Static candidates | Skinned candidates | Candidates passing samples | Static state warnings |
| --- | ---: | ---: | ---: | ---: | ---: | ---: |
| Single turn and hold | 2,300 | 229,855 | 218,584 | 123,720 | 0 | 3,847 |
| Eight turns | 4,254 | 236,395 | 87,874 | 31,831 | 0 | 2,041 |

Frames 1800–3399 of the hold alone had 286,146 candidates, averaging
178.84 per frame. There were no skinned state warnings. The eight-turn
run recorded details for warnings every 20 frames. All 90 recorded
warnings were static visits in mode (1,0,0) with shader BBD595C0A4132310,
LEQUAL and depth writes. Exclude that whole static mode from the timing
trial. These checks cover GPU sample counts. They cannot establish
that skipping a guest call leaves later renderer state unchanged or
that geometry past ordinal 128 is covered.
See `out/goal720/{livez,livepan}/{gen.py,report.py,report}` and
`out/goal720/liveab/proofs.py`.

### Timing same-frame queries and lighting rejection

A private build alternated between the normal submission schedule
and the multiple submissions plus visibility check. Both variants
included the generated entry hooks. Only the enabled variant requested
depth counters, polled at 32-draw intervals and returned early for
matching visits. The game still executed static mode (1,0,0). The two
enabled 420-frame intervals omitted 1,084 and 1,124 static visits and
6,561 and 6,590 skinned visits respectively. The table uses complete
timing windows inside the five intervals, excluding transitions.
The Lite held 1280×720, 4× filtering and 1020/460.8/1600 MHz in
Lighthouse, with no shader compilations in the retained windows.

| Schedule | Frames | Draws/frame | FPS | Game CPU ms | GPU spans ms | Render CPU ms | Over 17.5 ms |
| --- | ---: | ---: | ---: | ---: | ---: | ---: | ---: |
| Normal | 913 | 904.00 | 45.206 | 21.564 | 17.822 | 15.013 | 912 |
| Query and reject | 647 | 841.57 | 45.794 | 21.196 | 17.505 | 14.399 | 647 |

Both enabled intervals were faster than all three controls. The
game thread saved 0.369 ms on average, including the cost of the new
schedule. The GPU figure sums submitted spans and excludes gaps
between lists. Every enabled frame still missed the budget.
The experiment stays out of normal builds. Verifying later guest
state, covering complete depth visits and checking frame output
would be necessary before enabling it. The Lite returned to the
loader and removed the temporary NRO. See
`out/goal720/liveab/{gen.py,analysis.py,alternating.json,mission.log}`.

### Back-only traversal in the level update

The heavy profile had 3,742 samples in the level update, including
289 in the native plane tree walk (254 exclusive). A private variant
kept the guest stack frames but looped into a back child when the
front comparison would fail. On return it restored the outermost
distance and negative pushout. The candidate matched the generated
reference in 20,000 randomized cases on host GCC and again with
devkitA64 under QEMU. The tests reserve output capacity.

On the Lite, Lighthouse used 1280×720 throughout all 37 resolution
reports, 4× filtering and 1020/460.8/1600 MHz. Each group of four
frames used the original, candidate, candidate and original walk.
Times include all top-level calls and their descendants.

| Present range | Groups | Original µs/frame | Candidate µs/frame | Candidate wins |
| --- | ---: | ---: | ---: | ---: |
| 1100–3299 | 550 | 403.004 | 400.065 | 312 |
| 1800–3299, heavy view | 375 | 406.341 | 403.844 | 209 |

In the heavy view, the mean paired saving of 2.50 µs had a standard
error of 1.83 µs across groups. This is too small to justify duplicating
guest frame setup. Keep the existing walk. See
`out/goal720/walkloop/{loop.py,candidate.cpp,setup.py,mission.log,report.py,report}`.
The Lite returned to the loader, the temporary NRO was absent and
the shared lock was released.

The same heavy profile has 118 samples directly inside mutex operations
called by DrawIndexedVertices, 51 by SetTexture, 30 by SetPixelShader,
29 by SetPixelShaderConstant, 27 by SetVertexShader and 20 by
SetStreamSource. All 48 samples at svcArbitrateLock have rmutexLock
above mutexLock. Those waits do not establish contention on the
device's plain libnx mutex. Separate uncontended lock costs from
other recursive lock waits when evaluating draw submission.

Resolving the caller above pthread_mutex_lock against image_symbols.h
places all 48 arbitration samples in DirectSound. Stream frequency,
volume and status account for 13, 10 and 6 respectively. Listener
and stream position account for five each, DoWork and stream velocity
three each, listener orientation two and stream Process one.

### DirectSound wait costs in Lighthouse

A diagnostic build timed game-thread lock acquisition around device,
buffer and stream operations with the 19.2 MHz system counter. Both
schedules serialized reverb Set and Run on a dedicated mutex. In the
control the mixer also held the voice mutex through reverb and film
audio. The alternative released the voice mutex before both operations.
The experiment alternated five 420-frame intervals starting at Present
1800. All 2,100 frame records following the switches were present.
The timer includes uncontended lock overhead and preemption.

| Schedule | Frames | Acquisitions | Mean µs/frame | P95 µs/frame | P99 µs/frame |
| --- | ---: | ---: | ---: | ---: | ---: |
| Shared | 1,260 | 61,722 | 63.654 | 514.688 | 730.300 |
| Separate | 840 | 41,590 | 55.641 | 477.141 | 630.831 |

Complete frame timing windows excluding transitions held 1280×720,
4× filtering and 1020/460.8/1600 MHz with zero shader compilations.
The shared windows averaged 44.306 FPS, 21.426 ms game CPU and
17.814 ms GPU across 985 frames. Separate windows averaged 44.130 FPS,
21.428 ms game CPU and 17.825 ms GPU across 623 frames. There was one
audio underrun during startup and none in reports spanning the test.
The small mean lock difference did not translate to a throughput win.
Keep the original reverb lock. The loader resumed and the temporary
NRO was absent. See `out/goal720/audlock/{gen.py,waits.py,analysis.py,mission.log}`.

The trial moved stream counter updates inside the voice lock used
by VoiceCensus to prevent concurrent map access. The retained version
also caches each method's counter reference because map entries are
never erased. A separate host harness extracted the counter block,
ran four writers alongside census reads and verified all 420,000
updates across 21 methods. The cached references were added after
the hardware run. See `out/goal720/audlock/test.cpp`.

## State setters and internal reference counts

Two Lite trials used Lighthouse after the first turn, 1280×720, 4×
filtering, 1020/460.8/1600 MHz and five alternating 420-frame intervals.
The full timing windows had no shader compilations. Both included the
cached DirectSound stream counters and returned to the loader with
the temporary NRO removed.

In the first trial, zero of 2,519,040 simple state setter calls repeated
the mirrored value. Only 29,225 of 1,416,645 SetComplex calls did so.
The instrumented texture stage setters had no calls during these intervals.
Skipping unchanged marks saved only 0.022 ms in mean game CPU time
while GPU time varied by 0.151 ms. Keep the existing setters. See
`out/goal720/setmarks/{gen.py,analysis.py,report,mission.log}`.

The second trial timed the HLE call to D3D_InternalAddRef. For SC3's
unmapped stack ABI at 00425080 the wrapper restores all changed registers.
The new helper writes the argument and return sentinel, updates last_icall,
increments a non-null parent on a surface's first internal reference and
then increments the resource. Other images and ABIs keep guest dispatch.
The timing includes the timer overhead on both paths.

| Path | Frames | Calls | µs/frame | ns/call |
| --- | ---: | ---: | ---: | ---: |
| Guest dispatch | 1,260 | 1,699,215 | 226.43 | 167.90 |
| Direct | 840 | 1,132,980 | 62.20 | 46.11 |

Both direct intervals took under 63 µs/frame against at least 225 µs
in each control. In the complete reporting windows inside those intervals,
the game thread was faster in both direct windows than all three controls.

| Path | Frames | Draws/frame | FPS | Game CPU ms | GPU ms |
| --- | ---: | ---: | ---: | ---: | ---: |
| Guest dispatch | 828 | 896.55 | 45.531 | 21.382 | 17.744 |
| Direct | 737 | 896.50 | 45.704 | 21.245 | 17.903 |

The local saving was 0.164 ms/frame and the observed game CPU difference
was 0.137 ms/frame. GPU time varied in the opposite direction. These
short windows provide limited evidence for the size of an FPS change.
See `out/goal720/addrefab/{gen.py,calls.py,analysis.py,report,mission.log}`.

The regression test uses the SDK's CallGuest register handling and
generated SC3 routine with a fixed dispatch target. It compares all
context bytes and 512 bytes of guest memory in 100,000 cases, including
stack overlap, unaligned addresses and aliased parents. It passed GCC,
Clang and GCC address and undefined behavior sanitizers. The private
version also passed devkitA64 under QEMU. The normal Switch build with
the four experimental recompilation options compiled without the timers.

```sh
python3 switch/tools/test_addref.py --sdk out/nxlink/sdk --gen out/nxlink/gen
```

## Matched comparison of guarded register saves

The earlier narrow-save trial used separate launches with different
draw counts. The paired build contains both implementations of the
seven affected functions. Each wrapper checks a mode word once on
entry, calling one of two out-of-line bodies. The same 12 sites as
before save only the general registers touched by a matching small
leaf. Other targets retain the ordinary save and dispatch sequence.
At 0019DE5A the paired ARM64 fast path compares at 01032E7C and
stores last_icall, EAX and ESP on a hit. The ordinary version still
stores a vector pair at 01035894. Both preserve the guest stack push.

A host and devkitA64/QEMU harness ran 120,000 comparisons each,
alternating 5,000 hits and 5,000 misses at each site. This compared
all context bytes after materializing the caller's live registers
and all 1,536 bytes of test memory. The miss case uses a stand-in
that changes registers and memory. The tests cover the call statements,
not arbitrary execution through either enclosing function. Repeating
with the latest normal build's translated sources also passed, with
identical site and fast target lists. The paired NRO uses the earlier
profile's generated sources in both arms. Other indirect guards in
those partitions differ from the latest normal build.

The first log receiver terminated at 20.45 s before the switch points.
The console returned to the loader and the temporary file was absent.
The second launch used the identical NRO. See
`out/goal720/regnarrow/{gen.py,mesh.s,check.py,test.sh,latesttest.sh}`
and `out/goal720/regsecond/{analysis.py,mission.log,alternating.json}`.

The repeat used 1280×720, 4× filtering, 1020/460.8/1600 MHz and
five intervals of 420 frames. Complete reporting windows inside
these intervals had zero shader compilations.

| Register saves | Frames | Draws/frame | FPS | Game CPU ms | GPU ms |
| --- | ---: | ---: | ---: | ---: | ---: |
| Ordinary | 827 | 896.22 | 45.478 | 21.373 | 17.792 |
| Narrow | 643 | 896.86 | 45.421 | 21.306 | 17.784 |

Using all 2,100 frames between switch timestamps gives 45.486 and
45.472 FPS respectively. The 0.067 ms difference in game CPU is
smaller than the 0.106 ms range among controls and did not improve
throughput. Leave the guarded-save experiment out of the build.
The repeat exited to the loader, removed the temporary NRO and
released the hardware lock. The loader reported 77 of 96 thread
slots used.

## Device mutex on the game thread

The material traversal already compares cached texture and shader
handles before calling the D3D entry points, for example in the
Ghidra export of 002712AD. A different cost spans multiple entry
points. In the 15,269-sample heavy profile, 294 samples were in
mutexLock or mutexUnlock directly below a 0042xxxx D3D entry point,
including 118 from DrawIndexedVertices and 51 from SetTexture.
The sampled time includes necessary synchronization and instruction
stalls. It is not a measurement of time waiting for another thread.

A private build kept the existing TLS owner and recursion count.
On the alternative path the outer lock tried a weak acquire
compare-exchange from zero to threadGetCurHandle(). Unlock tried
a weak release compare-exchange from that exact handle to zero.
Both failures, including a changed waiter bit, went through libnx.
The handle recorded on acquisition determined the unlock path
even when Present switched modes before releasing the device.
This depends on the installed libnx mutex representation.

The linked DrawIndexedVertices contains ldaxr/stxr at 914B0/914BC
and ldxr/stlxr at 9157C/91588, with both fallback calls present.
A six-thread host model completed 600,000 nested critical sections
without overlap or lost updates. It simulated the waiter flag and
used host thread identities. This does not test kernel arbitration
or priority inheritance on Horizon. See
`out/goal720/caslock/{gen.py,fast.inc,test.py,draw.s,analysis.py}`.

The Lite ran five 420-frame intervals at 1280×720 with 4× filtering
and 1020/460.8/1600 MHz in the same Lighthouse hold. There were
no shader compilations in the complete reporting windows.

| Path | Frames | Draws/frame | FPS | Game CPU ms | GPU ms |
| --- | ---: | ---: | ---: | ---: | ---: |
| Standard | 1,014 | 890.64 | 45.578 | 21.320 | 17.684 |
| Inline attempt | 552 | 890.67 | 45.638 | 21.272 | 18.018 |

Across all 2,100 frames the switch timestamps give 45.537 and
45.682 FPS. The mean game CPU difference of 0.049 ms is smaller
than the 0.124 ms spread among the three controls. The experiment
adds a dependency on libnx internals for little measured benefit,
so the normal build keeps the original lock. The Lite returned to
the loader and the temporary NRO was absent. The lease was released.

## Later draw state after same-frame rejection

The earlier query experiment established sample counts for marked
draws. It left open whether omitting a guest visit also removes later
work outside those draws. Three private builds examine this in the
Lighthouse hold. Each uses the current frame's fence and depth results.
A matching depth draw observed after draw 128 before the candidate
disqualifies the key. These diagnostics add work to every draw and
are unsuitable for speed comparisons.

In a group of four observations the two outer ones always execute
all calls. The candidate draws in those observations are omitted
from the comparison list only. The middle two observations actually
skip eligible calls in a test group. Control groups execute all calls
in all four observations, excluding the corresponding draws from
the comparison lists. Each retained draw has a signature of primitive,
start and count, plus state fingerprints. The diagnostic flags a
repeated difference if both outer observations agree, both middle
observations agree and the middle value differs from the outer one.
This does not detect every change and cannot establish pixel equality.

The first run (`out/goal720/liverisk`) recorded 288 consecutive
four-frame groups. Even controls often alternated by two draws.
With all static candidates skipped, a frequent count pattern relative
to the first observation was −6, −4, −2 against −2, 0, −2 in controls.
This suggested four further missing draws beyond the tagged visits.

The second run (`out/goal720/liveodd`) compared even and odd frames
separately in eight-frame blocks. It also checked a CRC of actor IDs
and selected individual static candidates in visit order. Of 48 groups
each, the first candidate had 46 groups matching actor CRC, visit count
and outer exclusion counts, and the second had 47. For each candidate
35 groups had exactly two extra draws missing from both middle frames
and identical outer counts. No third candidate matched across all
four observations in this run. The first-visit control had 29 of 44
matched groups with identical counts throughout.

For skinned candidates, nine groups matched the actor and count checks
and all retained draw signatures. Across 7,177 aligned positions there
were 18 repeated differences in the raw floating-point pixel constants
and none in the other tested fields. Seven similarly aligned controls
had no repeated differences across 5,571 positions. ApplyPixelConstants
packs the written registers into the simple method table. The deko3d
backend reads its 18 pixel constants from that table. The raw array
alone cannot tell whether the GPU saw different pixel constants.

The third build restored the parent marker and key after each nested
mesh visit, counted nesting within selected visits and saved all 18
packed constants per retained draw. Each test compares the 72 bytes
in both middle observations against the first if both outer observations
match. The first receiver exited during startup. The Lite returned to
the loader and removed the file. The identical NRO completed on retry
(`out/goal720/liveparent/gen.py`, `out/goal720/parentretry/{mission.log,report.py,report}`).
It recorded all 288 groups over frames 1728–2879 at 1280×720, 4×
filtering and 1020/460.8/1600 MHz.

There were no nested mesh entries or nested draws under the selected
markers. For static visits one, two and three, respectively 15 of 42,
25 of 35 and 10 of 16 groups matching the actor and count checks
lost exactly two extra draws in both middle observations. Three fully
aligned first-visit groups also had six repeated differences in the
simple method table, with all packed constants identical. Exclude
static visits from further early rejection timing. Identifying which
later work consumes their effects requires tracing the subsequent
draw sequence.

| Skinned visits | Fully aligned groups | Retained positions | Repeated raw constant differences | Packed constant mismatches |
| --- | ---: | ---: | ---: | ---: |
| Control | 7 | 5,717 | 0 | 0 |
| Skipped in middle frames | 9 | 7,340 | 18 | 0 |

All outer packed values matched at these positions. The nine test
groups included 164 eligible visits per observation summed over groups,
covering 528 excluded draws per outer observation. No other tested
fingerprint showed a repeated difference there. Only nine of 48 test
groups met all alignment criteria. Index contents, resource contents,
guest writes and final rendered images remain unverified. Keep skinned
rejection experimental. The three diagnostics returned to the loader
and removed their temporary executables. The shared lease was released.

## Display readback and skinned draw inputs

The next private build left static visits enabled and used the skinned
test and control schedules in alternating eight-frame blocks. It copied
the finished 1280×720 swap image to CPU memory on even frames, after
the display pass and before presentation. The 320 readbacks from
frames 1728–2367 formed 40 four-image groups per schedule. No image
files were written on the console. The first receiver exited during
loading. The Lite returned to the loader with the temporary file
absent and the identical binary completed on retry. See
`out/goal720/skinpixels/gen.py` and `out/goal720/pixelretry/{mission.log,report.py,report}`.

For each pixel where both outer images agreed, count a repeat when
both middle images agreed with each other and differed from the outer
pair. Strong repeats have at least one RGB channel difference over
four units. Counts below sum pixel positions over the 40 groups.

| Schedule | Outer agreement | Repeats | Strong repeats | Peak RGB difference |
| --- | ---: | ---: | ---: | ---: |
| Control | 26,260,290 | 172,002 | 181 | 63 |
| Skinned rejection | 25,764,580 | 82,403 | 232 | 63 |

Even controls showed substantial temporal variation. The test had
fewer repeats overall but more strong repeats. Different simulation
times and animation prevent interpreting this as a same-frame comparison.
Only one test group met the full draw alignment checks. Its 855 positions
matched on packed constants, index CRCs, texture and palette header
CRCs and target header CRCs. Of those positions 783 also had stable
outer vertex buffer header CRCs, with no middle differences. These
diagnostics change frame pacing and provide no performance measurement.

### Aligning short draw sequences

A follow-up omitted display readback. For each same-parity group with
matching actor CRCs, nonzero equal visit counts and equal nonzero
outer exclusions, it compared the center draw of each seven-draw run
unique across each of the four lists. Repeated hash buckets were
discarded. The seven primitive, start and count signatures also had
to match. These signatures do not establish geometry identity. The
test compared index CRCs, header CRCs (12 or 20 bytes according to
resource type) and all 18 packed pixel constants. Each field was
tested only if both outer observations agreed on that field.

In `out/goal720/skinruns` the 86 eligible test groups gave 45,292
positions covering 27,973,570 index bytes per reference list summed
over those groups. All positions matched index CRCs, packed constants
and target headers. All 42,523 positions with stable outer stream
headers matched those too. Nine of 45,292 texture and palette header
comparisons differed in both middle frames, three each at group ends
2038, 2326 and 2471. The 83 eligible controls gave 43,709 positions
with no middle differences on any stable input tested, including
43,652 stable texture and palette header comparisons.

The next build reversed the phase of the test and control blocks
and logged each changed texture or palette header word. In
`out/goal720/skinfields`, the 83 eligible test groups gave 44,197
positions. None of the 44,182 stable outer texture and palette CRCs
differed in the middle frames. Four of 41,508 stable stream CRCs
changed in one middle frame each. No stream change repeated in both
middle observations. Packed constants, target headers and index CRCs
matched wherever stable. The 87 eligible controls gave 46,359
positions with no differences on stable inputs. The first run's nine
texture or palette differences remain unresolved by this reversal.

The extended original schedule in `out/goal720/skinorigin` finished
480 groups at 1280×720 and 1020/460.8/1600 MHz. The 116 eligible
test groups yielded 62,334 aligned positions. Of 62,333 stable outer
texture and palette comparisons, 33 changed in both middle observations.
All 33 had the same texture substitutions. Slot 1 changed from
00E6EB30 to 00EA6310 and slot 3 from 00660730 to 00B58640.
Both data pointers and formats changed too. Index CRCs, packed
constants and target headers matched throughout, as did all 58,695
stable stream comparisons. The 118 eligible control groups showed
zero changes across 63,396 stable texture and palette comparisons.

The substitutions could affect later draws. The test does not show
whether those slots were sampled or whether a visible pixel changed.
Keep skinned rejection disabled. The Lite returned to the loader,
the temporary NRO was absent and the lease was released.

## Checking four deferred texture stages together

Each draw still checks all 88 bytes of deferred guest state per stage.
On Switch, six NEON loads per table cover those bytes, with the last
load overlapping the preceding one by eight bytes. XOR and OR detect
differences, then pairwise unsigned maxima reduce all four stages to
one vector. One transfer to a general register supplies all four change
flags. Each changed stage keeps its original copy and dirty range.
The 176-byte render state comparison is unchanged.

The shared Lite ran the first-turn Lighthouse hold at 1280×720, 4×
filtering and 1020/460.8/1600 MHz. Frames 1800–3299 alternated in
375 groups, each with the original routine on the outer two frames and
the NEON version on the middle two. The system counter measured each
call including timer overhead and any preemption.

| SyncDeferred | Calls | Mean µs/frame | Median µs/frame | P90 µs/frame |
| --- | ---: | ---: | ---: | ---: |
| Separate checks | 660,513 | 348.961 | 344.948 | 358.844 |
| Combined checks | 660,517 | 286.903 | 284.557 | 296.953 |

The combined checks saved 62.058 µs/frame (17.8% of the routine).
They were faster in all 375 groups, also after normalizing for the
number of calls per frame. The mean paired difference per call was
70.47 ns. The experiment isolates routine cost and cannot establish
a whole-game FPS gain. The Lite returned to the loader, the temporary
NRO was absent and the lock was released.

The integrated code matched the original render state, texture stages
and dirty words in 50,000 ARM64 cases under QEMU. The host fallback
passed the same cases with address and undefined behavior sanitizers.
The normal Switch object's 900-byte function matched the timed NEON
routine in disassembly and relocations after normalizing the function
name. See `out/goal720/stagepair/{setup.py,finaltest.py,report.py,mission.log}`.

## Short material checks on the game thread

Ghidra's 001C539B export shows a six-entry scan with a virtual call
at 001C53D7. One target, 00178D32, performs another six-entry scan
with a similar call at 00178D48. Both frequently reach 0017A9E6.
When the link at ECX+0xA0 is zero, the translated routine reads
bit 9 at ECX+0x98. It also writes three stack words. Neither call
needs a round trip through the register context in that case.

The optional `PASS_ESP=1 GUARD_ICALLS=1` path now checks the target,
link and possible guest stack overlap after pushing the return PC.
It preserves the callee pushes, last indirect target and return state.
Other cases use the previous dispatch. The transformation requires
matching source hashes for both callers and the callee, along with
the existing map check and weak alias verification for 0017A9E6
in both linked images. The normal Switch build succeeded.

A host comparison checked the context and 8192 guest bytes in 100,000
randomized cases, including nested scans and early returns. The test
used the translated zero-link branch and matching stubs on both sides
for linked objects and unknown virtual calls. The generated caller
bodies in the normal build matched both timed versions of the optimized
callers after accounting for the diagnostic function names.

Two shared Lite runs used the first Lighthouse turn at 1280×720,
4× filtering and 1020/460.8/1600 MHz. Both returned to the loader
and confirmed the temporary NRO was absent. The first timed 001C539B
including nested calls. All 1,500 frames made 583 calls each. Across
375 groups, outer control frames averaged 364.288 µs and middle test
frames averaged 227.988 µs. Every group favored the shortcut.
See `out/goal720/matleaf/{gen.py,test.py,verify.py,report,mission.log}`.

The second run removed the per-call timers and alternated five 420-frame
intervals. Complete reporting windows away from switches gave the
following results with zero shader compilations.

| Path | Frames | Draws/frame | FPS | Game CPU ms | GPU ms |
| --- | ---: | ---: | ---: | ---: | ---: |
| Control | 945 | 860.60 | 46.830 | 20.770 | 17.356 |
| Material shortcut | 569 | 860.33 | 46.993 | 20.677 | 17.551 |

Both test windows used less game CPU time than all three controls.
The mean saving was 0.092 ms/frame. GPU time varied in the opposite
direction. All 2,100 frames measured by switch timestamps gave
46.705 and 47.027 FPS respectively. These small throughput differences
are specific to this run. The view had fewer draws than earlier runs
near 890 draws/frame. See `out/goal720/matpair/{analysis.py,report,mission.log}`.

## Grouping conversions within two SC3 packers

The earlier opening trace in `out/goal720/dcalls/2050.json` counted
1,320 calls per frame to 003545B0 from 001290A1 and 1,080 from
001D2626. The Ghidra exports in `out/goal720/ftol/ghidra` and the
translated code show groups of three conversions with byte shifts.
Fourteen groups use the same scale and bias in x87 registers. One
other group reads guest globals and remains unchanged.

For SC3, `PASS_ESP=1 PACK_FTOL=1` enables an optional transformation
in `switch/tools/pass_esp.py`. It checks hashes of the translated
sequences before inserting calls to SC3PackPair. The helper computes
the second and third values at guest precision and accepts finite
components in [0,256) with the third at least one. It declines possible
scratch aliases and runs the original sequence during CT_VERIFY_HOT.
The first two conversions then reduce to unsigned truncations. The
original second shift supplies the flags. The final conversion replaces
the preceding frame, residual, registers and popped x87 slots. The
retained calls still use the native 003545B0 implementation.

The Lite held the first Lighthouse turn at 1280×720 with 4× filtering
and clocks of 1020/460.8/1600 MHz. Both paths included the material
shortcut. A private helper checked a runtime selector before attempting
the conversions. Five alternating 420-frame intervals produced these
complete reporting windows with zero shader compilations.

| Path | Frames | Draws/frame | FPS | Game CPU ms | GPU ms |
| --- | ---: | ---: | ---: | ---: | ---: |
| Original conversions | 854 | 865.44 | 47.024 | 20.721 | 17.412 |
| Grouped | 666 | 865.57 | 47.121 | 20.630 | 17.429 |

The two grouped windows averaged 20.629 and 20.631 ms game CPU.
The controls ranged from 20.690 to 20.744 ms. Both groups paid
the selector overhead. The 0.091 ms game CPU difference is small
and the 0.098 FPS change may include pacing noise. The faster group
still exceeded 16.667 ms by 3.96 ms game CPU and 0.76 ms GPU.
The Lite returned to the loader, the temporary NRO was absent and
the shared lease was released.

The normal Switch build completed with `PASS_ESP=1 MESH_CULL=1
INLINE_LEAVES=1 GUARD_ICALLS=1 PACK_FTOL=1`. Its complete 001D2626
ARM64 object matched the original caller in 200,000 QEMU cases. The
11 modified blocks from 001290A1 matched in 220,000 ARM64 cases.
The second comparison covers the blocks individually. The surrounding
function was outside that test. The on-device timing used the private
selector build. See `out/goal720/fttrip/{analysis.py,report,mission.log,
finaltest.sh,finalcheck.sh}`.

Run `python3 switch/tools/test_pack_ftol.py --sdk out/nxlink/sdk --gen
out/nxlink/gen` for the host comparison of all 14 groups. All 280,000
cases passed both normally and with `--cxx 'g++ -fsanitize=address,undefined
-fno-sanitize-recover=all'`, comparing flags, context and guest memory.

## Combined game thread after grouped conversions

Three Grey Lite runs used the same benchmark binary (SHA-256
`65996f8bca7297bd122e22ca01e7ebd7d607e9c2449e81e1e82e8b27bb36eb23`).
It linked the five-option build's generated objects and native packer
with the first-turn benchmark harness. The Lite reported 1280×720,
4× filtering and 1020/460.8/1600 MHz. The sampled runs left the
hash-matched NRO on the SD card. The unsampled run removed it and
confirmed its absence. All three returned to the loader.

In `out/goal720/tripprof` the default depth of 12 capped 17,380 of
17,796 gameplay samples. The repeat in `out/goal720/tripdeep` used
`CT_PROF_STACK_FRAMES=96` at 800 Hz and a 30-second dump interval.
The cumulative depth cap count remained at 503 from the first dump
through the second. All 15,271 samples in 4,443 paths reconciled with
the self, inclusive and instruction histograms. No paths were dropped
and pause, context and resume failures were zero. Only complete service
windows between the first chain export ending at 45.829 s and the
second snapshot at 65.883 s enter the timing comparison.

| Run | Frames | Draws/frame | FPS | Game CPU ms | Render CPU ms | GPU ms |
| --- | ---: | ---: | ---: | ---: | ---: | ---: |
| 96 frames deep | 828 | 877.78 | 45.548 | 21.219 | 14.506 | 17.526 |
| Sampling off | 857 | 865.78 | 47.057 | 20.624 | 14.197 | 17.553 |

No shaders compiled in the two holds. Different draw counts prevent
attributing their difference entirely to sampling. In the unsampled
hold 853 of 857 frames exceeded 17.5 ms. See `out/goal720/tripbase/report`.

The same exclusive stack partition as the earlier heavy profile gives
5.073 ms static mesh, 2.365 ms skinned mesh, 1.355 ms other object
dispatch, 5.682 ms remaining scene rendering, 5.508 ms level tick
and 1.889 ms other. These are estimated wall times. SendState had
428 self samples and 866 inclusive. The two mesh paths alone include
1.073 ms in SendState and a separate 1.414 ms in 0027363C outside
higher-priority draw and state categories. See `tripdeep/meshcost.py`.

Guest memory instructions accounted for 4,657 samples (30.50%).
Another 1,756 (11.50%) accessed guest architectural context, including
520 in direct call regions, 397 in indirect call regions, 397 at entry,
339 in returns, 102 in bodies and one in a tail call. The deepest
profile shows 93 context samples in the static mesh function and 39
in 00011674. These costs overlap the stack partition. See
`tripdeep/{report.sh,translation.md,contextcost.py,compare.py}`.

## Array construction through 00011674

In the deep capture 00011674 had 92 self samples. The earlier
200-frame trace recorded 341 direct calls per frame from instrumented
sites. For example, 00270D2C and 00270D42 construct eight and nine
16-byte entries per invocation via 00188D91, which copies ECX to EAX.
002329CF constructs 128 records with 0022FFB5, which writes four words
and sets XMM0. The virtual call reads its target from the argument list.

The first private build kept the original loop and advanced to the last
iteration for 00188D91. It passed 100,000 ARM64 comparisons but gave
46.721 FPS and 20.775 ms game CPU against 46.728 FPS and 20.764 ms
in controls. The control windows spanned 20.727–20.789 ms. That
version was discarded. See `out/goal720/ctorpair/{gen.py,test.sh,report}`.

The next version handles both callbacks before entering the loop. It
preserves the guest saves, return PC, last indirect target, registers
and output records. A stride other than 16 for 0022FFB5, address wrap,
overlap with stack or constant, a different callback, and small or
exceptional counts retain the original. The shared Lite ran the
first-turn hold at 1280×720, 4× filtering and 1020/460.8/1600 MHz.
The counter around 00011674 includes timer overhead and preemption.

| Path | Calls | Mean µs/frame | Median µs/frame | P90 µs/frame |
| --- | ---: | ---: | ---: | ---: |
| Original | 344,343 | 116.739 | 114.661 | 121.474 |
| Both callbacks | 344,334 | 26.405 | 25.573 | 28.073 |

All 375 four-frame groups favored the new routine. Restricting to the
374 groups with equal calls gave a 90.340 µs/frame difference. The
private version and the integrated version each passed 100,000 ARM64
comparisons with the prior compiled object. The latter also included
guest stack and constant aliases. See `out/goal720/ctorfull/{gen.py,
test.sh,integrated.sh,report}`.

The integrated build uses the existing SC3 `GUARD_ICALLS=1` option.
The pass requires both inline callback targets at 00011686, verifies
weak aliases on the original and final link, and checks hashes of the
three translated bodies. The private ESP entry must be present.

### Frame timing with both callback shortcuts

The first log receiver stopped during loading. The console returned
to the loader and the temporary NRO was absent. The retry used the
same SHA-256 and completed all five 420-frame intervals. It selected
between the integrated 00011674 body and the same body without its
new guard. No per-call timers ran. The generated source comparison
in `out/goal720/ctorab/gen.py` checked the control against the previous
combined build. All retained service windows ran at 1280×720 with
4× filtering, 1020/460.8/1600 MHz and zero shader compilations.

| Path | Frames | Draws/frame | FPS | Game CPU ms | GPU ms |
| --- | ---: | ---: | ---: | ---: | ---: |
| Control | 949 | 860.70 | 46.998 | 20.582 | 17.459 |
| Both shortcuts | 574 | 860.67 | 47.334 | 20.511 | 17.471 |

Both test windows averaged less game CPU time than all three controls.
The mean saving of 0.071 ms/frame was smaller than the earlier timed
routine difference. Using switch timestamps over all 2,100 frames
gave 47.055 FPS control and 47.300 FPS with both shortcuts. The
remaining mean gaps are 3.84 ms game CPU and 0.80 ms GPU before
allowing for frame variation. The Lite returned to the loader, the
temporary NRO was absent and the shared lease was released. See
`out/goal720/ctorretry/{analysis.py,report,mission.log}`.

### Specializing the ordinary state records on Switch

The 96-frame game-thread sample in `out/goal720/tripdeep` attributed
246 self samples to the raw piece loop. The Switch writer now reserves
space for the maximum ordinary record set once and uses compile-time
lengths for the edges of each range. The ranges are disjoint, so the
reader can apply their partial records before the full pieces. Constants,
fixed-function state and the comparison path retain their previous writers.

The host differential test in `out/goal720/rawpair/check.cpp` used the
original ranges and checked 30,002 dirty masks under ASan and UBSan,
including every single bit, empty and full masks, variable alignment,
payloads, record boundaries, byte counts and buffer guards. All passed.

The Lite alternated paths every 420 presents from 1800 to 3900 in the
Lighthouse first-turn hold. Five complete intervals at 1280×720, 4×
filtering and 1020/460.8/1600 MHz had zero shader compilations.
See `out/goal720/rawpair/{analysis.py,report,mission.log}`.

| Path | Frames | Draws/frame | FPS | Game ms | Capture ms | GPU ms |
| --- | ---: | ---: | ---: | ---: | ---: | ---: |
| Original | 862 | 862.78 | 47.428 | 20.491 | 1.528 | 17.372 |
| Specialized | 674 | 862.57 | 47.661 | 20.305 | 1.376 | 17.382 |

Capture saved 0.152 ms/frame consistently. FPS varied across windows.
The remaining mean gaps to 60 FPS are 3.64 ms on the game thread and
0.72 ms on the GPU. These stages overlap. The integrated Switch writer
with CT_VERIFY_STATE=1 reported 2,040,624 state captures and 12,973,682
resource lookups with zero differences in `out/goal720/rawverify/mission.log`.
Both tests returned to the loader, removed the temporary NRO and released
the shared Lite lock. The regular Switch build also succeeded.

### Combining the first two axis rotations

In `tripdeep/edges.csv`, 213 of 285 samples in 00040F13 came from
00040F7C or 000411A6. Each constructs three matrices on the same guest
stack and runs 00040F13 three times. With `ROTATE_PAIR=1 PASS_ESP=1`
the Switch SC3 build handles the first two calls together in NEON.
The second rotation consumes float-rounded results from the first.
The final generated call writes the surviving x87 values, matrix and
nested stack. The generator checks both translated routines through
their returns against known hashes. Reduced precision, reverse copies,
overlap, changed constants and nonfinite results use the original path.

The two paths alternated every 420 presents in a single Lighthouse
launch at 1280×720 with 4× filtering and 1020/460.8/1600 MHz clocks.
The complete windows had zero shader compilations. This view averaged
820 draws, fewer than the earlier 863-draw state capture test. Compare
only the rows in this launch. See `out/goal720/rotpair/report`.

| Path | Frames | Draws/frame | FPS | Game ms | GPU ms |
| --- | ---: | ---: | ---: | ---: | ---: |
| Original | 803 | 819.75 | 49.685 | 19.497 | 17.007 |
| Paired | 604 | 820.33 | 49.737 | 19.370 | 16.966 |

The game-thread saving was 0.127 ms. The change in FPS was small.
A separate timed run lost the receiver at startup. After checking
the loader and temporary file, the identical binary ran again.
At presents 1800–3399 the order in each four-frame group was original,
paired, paired, original. Timing included counter reads and preemption.

| Path | Calls | Mean µs/frame | Median µs/frame |
| --- | ---: | ---: | ---: |
| Original | 331,266 | 427.40 | 422.84 |
| Paired | 331,268 | 275.43 | 271.67 |

All 331,268 paired calls took the fast path. All 400 groups favored
it. The 362 groups with equal call counts saved 152.24 µs/frame on
average. See `out/goal720/rotretry/{report.py,report,mission.log}`.
The Lite returned to the loader, the temporary NRO was absent and
the lock was released. The final run reported 91 of 96 thread slots
in use. Check the loader before another test.

The normal build with all six performance options linked both calls.
The ARM64 differential harness ran 200,000 randomized comparisons
of both final generated callers against their previous versions under
QEMU. It checked the returned ESP, full context and 1 KiB of writable
guest data including stack, coordinates and angles. Both sides used
the same stub for 00040F13's exceptional fallback. See
`out/goal720/rotpair/{check.py,check.sh,diff.cpp}`. Timings are from
the instrumented builds. The regular NRO has no benchmark switches.

### Lossless compression for the 720p feedback copy

The scene and glow sources already had hardware compression. Their
feedback images, which the renderer draws before sampling a target
that is still bound for output, did not. Four Lite launches used
fixed 1280×720, 4× filtering and 1020/460.8/1600 MHz clocks with the
six optional recompilation settings including ROTATE_PAIR.

A first comparison alternated compression and fragment ordering on
BGRA8 targets in four combinations. Compression appeared to save
0.104 ms in the hold with normal ordering, but switching images
changed the average count of full barriers from 16.50 to 16.25.
The broader fragment ordering remains experimental. See
`out/goal720/fbcompress/{gen.py,report}`.

The next trial retained normal ordering and alternated compression
every eight frames. At frames 1200 through 3100 in steps of 100 it
drew both copies of each of the five targets from the same source.
Every byte matched the source and the other copy, covering 100
comparisons and 20,172,800 BGRA8 pixels. The targets were 32, 64,
128 and 256 pixels square and 1280×720. Excluding readback groups,
additional per-shader timestamps and the first frame after each
switch, compression saved 0.197 ms in the opening and 0.056 ms
after the turn. Both paths used 16 full and 20 fragment barriers
in the hold. See `out/goal720/fbisolate/{isolate.py,report}`.

A third trial isolated the full-screen and smaller images with four
frames per setting and all four settings per 16-frame group, varying
the order. Each setting's first frame and groups with extra shader
timestamps were excluded. The opening had 42 frames per setting,
the hold 282. All had five feedback draws and identical barrier
counts within each view. See `out/goal720/fbsize/{report.py,report}`.

| Compressed copies | Opening GPU ms | Hold GPU ms | Hold draws |
| --- | ---: | ---: | ---: |
| None | 18.506 | 17.912 | 914.52 |
| Scene | 18.443 | 17.822 | 914.50 |
| Glow | 18.499 | 17.935 | 914.42 |
| Both | 18.409 | 17.834 | 914.45 |

The scene copy alone won 57 of 94 hold groups. Only the SC3 3D
feedback copy at 1280×720 in BGRA8 now inherits rt_compress_.
CT_RT_COMPRESS=0 disables it along with target compression.
No barrier policy, sampling or shader changes were made.

The normal NRO built successfully. The scripted build with comparison
code removed measured 52.005 FPS over 4,090 frames from 27.407 to
106.049 s, including four shader compilations. The stationary view
from 41.518 to 106.049 s had zero compilations, 756.87 draws/frame
and 51.603 FPS over 3,330 frames. Game, render and GPU averaged
18.770, 12.556 and 16.595 ms. Of those frames, 3,312 exceeded
17.5 ms. The opening's short 107-frame window measured 18.46 ms GPU.
The hold had fewer draws than the compression comparison. The four
launches exited to the loader, removed the temporary NRO and released
the shared lease. See `out/goal720/fbfull/{window.py,report,hold.json}`.

### Four-slot lookup in 00236169

The Ghidra export in `out/nxlink/profile/ghidra/00236169.c` and the
translated instructions at 002362C1–0023631D show a virtual lookup
followed by a scan of four entries. For 00182CBD and 000A95FE the
lookup itself scans for the first occupied slot. The GUARD_ICALLS
pass now keeps those leaf operations in the caller's local registers
and skips the second loop on a complete miss when the loop counter
cannot alias either input. Matches retain every original callback,
including duplicates and the possibility that a callback changes
the remaining entries. The pass requires the existing weak-symbol
and profile checks and hashes of the caller and both leaf bodies.

Three Lite trials held Lighthouse at 1280×720 with 4× filtering and
actual CPU/GPU/memory clocks of 1020/460.8/1600 MHz.

1. The timed prototype specialized three virtual calls. Across
   400 groups of four frames, inclusive time inside 00236169 fell
   from 719.06 to 647.37 µs/frame with 391 wins. Its child 00231B72
   saved 4.13 µs and 0023644D saved 12.07 µs. Timings overlap and
   include preemption and instrumentation. Only the 00236169 change
   advanced. See `out/goal720/scanlist/{gen.py,report}`.
2. Without per-call timers, five intervals of 420 frames at about
   876 draws/frame averaged 20.239 ms game CPU and 47.940 FPS for
   the control, 20.224 ms and 47.964 FPS with the shortcut. Complete
   windows had zero shader compilations. See
   `out/goal720/scanpair/{analysis.py,report}`.
3. Reusing the same compiled caller, the next run sampled the game
   thread's ThreadTickCount at Present. Each group randomly selected
   original/fast/fast/original or its reverse. All 2,400 counter reads
   in the measured interval succeeded. In 600 groups, game CPU dropped
   from 19.925 to 19.891 ms/frame. The 521 groups with equal total
   draws averaged 825.55 draws/frame in both arms. CPU fell from
   19.920 to 19.887 ms (mean difference 33.2 µs, median 29.2 µs,
   group standard error 9.3 µs). No group had four identical counts.
   The wall-time difference of 108.7 µs had a standard error of
   135.6 µs. A throughput gain remains uncertain. See
   `out/goal720/scancpu/{gen.py,report.py,report}`.

The normal Switch build succeeded. Its 00236169 body matched the
tested variant after normalizing whitespace and hexadecimal case.
The final extracted sequences passed 120,000 comparisons each on
host and ARM64 QEMU and a host AddressSanitizer repeat. Of those,
40,000 per run exercised the changed site. The harness compares
guest context after live register stores and 4 KiB of memory with
stand-ins for the fallback and match callback. An initial harness
bug let overlapping test data corrupt the next-node pointer in the
original path. The corrected setup writes the pointer last. See
`out/goal720/scanpair/{check.py,test.sh}`. All 13 pass generator tests
passed. Each trial returned to the loader, removed the temporary
NRO and released the shared Lite lock.

### Short MOVSD sequences across the hot partitions

The earlier `tripdeep/memory.json` attributed 232 samples to string
MOVSD, including 34 in the two rotation callers subsequently changed.
`MOVE_WORDS=1` with `PASS_ESP=1` combines exact runs of three or four
word moves. It uses a temporary for forward copies where no write
can change a later read. Reverse copies, potentially wrapping ranges
and forward copies overwriting later inputs retain the original
element order. Labels interrupt the match. The option defaults off.

The Lite ran three fixed 1280×720 Lighthouse tests with 4× filtering
and CPU/GPU/memory clocks of 1020/460.8/1600 MHz. Two comparisons
used both versions of 221 functions, covering 1,242 triples and 86
four-word copies. Both versions used the same selector at entry.

* At presents 1700–4099 the selector varied by four-frame groups,
  randomly choosing original/fast/fast/original or the reverse.
  Game-thread CPU time measured with ThreadTickCount fell from
  20.280 to 20.223 ms. In the 527 groups with equal draw totals
  (839.70 draws/frame) it fell from 20.272 to 20.213 ms. The
  difference averaged 59.0 µs with a group standard error of 9.6 µs.
  Across all frames the mean saving was 50.6 µs on switches and
  65.7 µs when repeating the previous mode. Wall time was noisier.
  See `out/goal720/movepair/{gen.py,report.py,report}`.
* Switching every 420 frames gave five intervals with zero shader
  compilations in the retained windows. The control averaged 47.819
  FPS and 20.316 ms game CPU over 868 frames at 862.33 draws/frame.
  The candidate averaged 47.931 FPS and 20.267 ms over 582 frames
  at 863.33 draws/frame. GPU time also varied from 17.237 to 17.158 ms.
  The CPU difference is more consistent across tests than the FPS
  difference. See `out/goal720/movelong/{analysis.py,report}`.

The normal build with all seven optional settings also combined 28
sequences in inlined helpers, totaling 1,267 triples and 89 four-word
copies. Expanding the calls back to individual moves and removing
the helper reproduced all 14 previous generated partitions byte for
byte. See `out/goal720/movepair/check.py`. The final helper passed
200,000 cases each on host with UBSan and freestanding ARM64/QEMU,
including overlap, direction, unaligned addresses and 32-bit wrap.
See `out/goal720/movepair/finaltest.sh`, the standalone Linux host
test `switch/tools/test_move_words.cpp` and 15 passing generator tests.

The integrated scripted run used the same generated objects with
no mode switches. The full window from 26.761 to 105.498 s averaged
49.292 FPS across 3,881 frames with four shader compilations. The
opening averaged 52.850 FPS for 213 frames. The stationary view from
40.893 to 105.498 s had no compilations, 832.56 draws/frame and
48.605 FPS over 3,140 frames. Game, render and GPU times averaged
19.927, 14.056 and 17.003 ms. In 32 reporting windows the median
of the individual p50s was 20.34 ms, the median p90 was 21.015 ms
and the maximum was 31.15 ms. There were 3,129 frames over 17.5 ms.
The remaining mean gaps are 3.26 ms game CPU and 0.34 ms GPU in
this view. All trials returned to the loader, removed the temporary
NRO and released the lease. The final run reported 77 of 96 thread
slots used. See `out/goal720/movefull/{window.py,report,hold.json}`.

## Draw timing and combined state commands

The Lite ran 600 groups of four frames at presents 1700–4099. Each
group used all four combinations in a randomized XOR order at fixed
1280×720, 4× filtering and 1020/460.8/1600 MHz. Combining raw state
and draw commands preserved the original batch submission threshold.

| Command format | Draw timers | Draws/frame | Game thread CPU ms | FPS |
| --- | --- | ---: | ---: | ---: |
| Separate | On | 825.795 | 19.6458 | 47.83 |
| Separate | Off | 825.865 | 19.6358 | 48.07 |
| Combined | On | 825.783 | 19.6007 | 47.77 |
| Combined | Off | 825.872 | 19.6112 | 47.89 |

Combining commands saved 45.1 µs with timers and 24.6 µs without
them, with group standard errors of 11.1 and 10.3 µs. Disabling
timers gave inconsistent results. No mode clearly improved FPS.
The diagnostic stayed outside the normal build. The Lite returned
to the loader, the temporary NRO was absent and the lease was
released. See `out/goal720/cmdpair/{gen.py,report.py,report}`.

## Recording consecutive raw draws

The render thread now receives raw draws in runs. Each 32-byte record
locates the state delta and index data in the batch, identifies shader
changes and includes the three draw arguments. Each intervening command
ends a run. A new run counts as two original commands for its first draw
and every further draw adds two, preserving the submission boundary.
The consumer applies each delta immediately before the corresponding
draw. Batches clear both the records and the command count adjustment
before reuse. Other capture modes retain separate commands.

The A/B prototype used 600 four-frame groups at presents 1700–4099,
randomly alternating the order of the two outer and two inner frames.
Both versions kept the timers. The Lite reported fixed 1280×720, 4×
filtering and clocks of 1020/460.8/1600 MHz.

| Path | Frames | Draws/frame | Game thread CPU ms | FPS |
| --- | ---: | ---: | ---: | ---: |
| Separate commands | 1,200 | 833.865 | 20.0522 | 46.841 |
| Compact runs | 1,200 | 833.865 | 19.9730 | 46.927 |

The mean CPU saving was 79.2 µs per frame with a group standard error
of 9.0 µs. The 496 groups with identical draw counts in all four frames
gave 75.8 µs with a standard error of 9.8 µs. The wall time difference
of 38.8 µs had a standard error of 137.1 µs. This establishes a small
CPU saving in the prototype. The throughput change remains uncertain.
See `out/goal720/cmdruns/{gen.py,report.py,report}`.

The integrated version shares state replay for single commands and
runs. The normal Switch build passed with the seven optional settings.
The render thread objects in that build and the verification build
had identical disassembly after excluding the object path. Log capture
ended early in `runverify` and `runcheck`. The Lite returned to the
loader and removed the temporary NRO in both cases.

The complete 66-second repeat in `out/goal720/runstate/` used the same
verification NRO with CT_VERIFY_STATE=1. The script turned at 32.066 s.
The 62.011 s report recorded 1,511,008 state comparisons and 9,524,921
resource lookups with zero differences. No errors appeared in the log.
These comparisons cover capture state and resource headers. They do
not check final pixels or measure normal throughput. The trial returned
to the loader with 77 of 96 thread slots used, confirmed the temporary
NRO absent and released the lease.

## Native mesh section dispatch and material checks

The optional SC3 build flag `MESH_SUBMIT=1` requires `GUARD_ICALLS=1`
and `PASS_ESP=1`. The Lite trials also used the existing mesh culling,
leaf inlining, rotation, conversion and short MOVSD options. The new
pass changes only hot partition 0. It checks the original bodies by
hash, the unique function mappings and continuation exclusions, and
the weak symbols in both linked images.

* The static mesh path from 0019DE4A to 0019DED5 now selects the pass
  and submits a section in C++. The read-only Ghidra export is in
  `out/nxlink/profile/ghidra/0019d5d1.c`. The generated x86 operations
  supply the guest stack writes and the call sequence on a miss.
* The static and skinned submission sites recognize 001C53EE and
  001C5809. They prepare the arguments for the original renderer and
  handle the one-slot overlay and six-slot material checks in native
  code. The slots are snapshotted in guest memory so callbacks can
  change later checks. Only the unlinked branch of 0017A9E6 takes
  the bit-test shortcut. Unknown methods still dispatch normally.
* Constant predicates, the material slot lookup and the empty method
  can bypass general and vector register transfers. Each hit preserves
  the return word, stack adjustment and last indirect target.

The differential harness compares 100,000 randomized static section
executions against the original translated block. It checks the draw
decision, registers and all 8,192 guest bytes, including renderer
arguments copied by a stub. It uses shared stubs for linked material
calls, unrecognized callbacks and the renderer. The additional 18
leaf sites each get 3,000 comparisons including misses. These tests
cover the changed code, not the complete rendering of a scene.

```sh
python3 switch/tools/test_pass_esp.py
python3 switch/tools/test_mesh_submit.py out/nxlink/gen --cxx 'g++ -fsanitize=undefined,address -fno-sanitize-recover=all'
python3 switch/tools/test_mesh_submit.py out/nxlink/gen --arm --cxx /opt/devkitpro/devkitA64/bin/aarch64-none-elf-g++
```

All 16 generator tests passed. The host sanitizer run and ARM64
QEMU run passed 154,000 comparisons each. The ARM harness uses Clang
to compile the translated code and devkitA64 to link. GCC 16.1 had
an internal compiler error compiling the expanded synthetic harness.

Each comparison on the grey Lite ran at fixed 1280×720 with 4×
filtering and clocks of 1020/460.8/1600 MHz. Each of 600 groups had
two control and two candidate frames, using a randomized choice of
which mode took the outer frames. The selectors were at the entry
of 0019D5D1 and 001B87CB. Positive savings favor the candidate.

| Comparison | Control CPU ms | Candidate CPU ms | Saving µs | Group SE µs |
| --- | ---: | ---: | ---: | ---: |
| Initial code | 19.9464 | 20.2392 | −292.8 | 9.1 |
| Inlined predicates and local scan registers | 19.8645 | 19.8156 | 48.8 | 8.0 |
| Extra skinned site and 18 leaf calls | 19.9237 | 19.8303 | 93.3 | 8.4 |

In the first build Clang emitted a separate lambda operator and the
static mesh function grew from 0x2A40 to 0x41F8 bytes. Forcing both
lambdas inline and keeping the slot iterator in locals brought that
function to 0x2A24 bytes in the second comparison. The third added
the skinned call at 001B959B identified in the earlier indirect trace
and the leaf shortcuts. Its 531 groups with matched draw totals
averaged 832.99 draws/frame in both arms, saving 93.6 µs with a group
standard error of 8.9 µs. Full-window throughput was 47.119 and
47.308 FPS. Wall-time saving was 85.0 µs with a standard error of
136.6 µs and changed sign in the matched subset. The CPU improvement
is consistent across those subsets. The FPS difference is inconclusive.

See the reports in `out/goal720/{meshbench,meshfast,meshwidebench}`
and the build scripts in `out/goal720/{meshsubmit,meshinline,meshwide}`.
Each run returned to the loader, confirmed temporary NRO removal and
released the shared lease. The final normal build is archived locally
at `out/goal720/meshsubmit/chaostheory.zip`. Its uncompressed NRO has
SHA-256 `8be6735b8ec279f964dc3fdec46725e6da6917c216283909714d6b3eef31b943`.

The integrated benchmark used the normal build's generated objects
with no mode selector. The harness NRO differs from the normal NRO
because it adds the scripted input and logging setup. The first turn
occurred at 31.425 s. At fixed 1280×720 and 4× filtering the full
26.875–105.647 s window averaged 49.854 FPS over 3,927 frames with
four shader compilations. The heavy hold at 40.974–105.647 s averaged
49.265 FPS over 3,186 frames at 832.87 draws/frame and zero shader
compilations. Game CPU averaged 19.735 ms, render CPU 13.499 ms and
GPU 16.924 ms. Of these frames 3,174 exceeded 17.5 ms. Reaching the
16.667 ms budget requires at least another 3.07 ms on the game thread
and 0.26 ms on the GPU in this view. The earlier 48.605 FPS hold
predates both compact draw runs and mesh dispatch, so the change
between launches cannot be assigned to this pass alone. The Lite
returned to the loader with 62 of 96 thread slots in use. The temporary
NRO was absent and the lock released. See `out/goal720/meshhold/` for
the report, mission log, hold.json and a visual check in menu8.jpg.

### Where the indexed draw time goes

These diagnostic runs used Lighthouse at 1280×720, 4× anisotropy and
1020/460.8/1600 MHz CPU/GPU/memory. None of the bypasses are enabled
in the game. Results are in `out/goal720/` under the names below.

* In `ceilingrun`, skipping the call to 0042F500 after state flush
  reduced game CPU from 19.961 and 19.882 ms in surrounding controls to
  16.363 ms for 80 retained frames. Draws fell from 819 to 72. Frame
  time was still 17.828 ms with almost all indexed geometry missing.
  This single block measures the effect of deleting work across both
  threads and the GPU. The following material dispatch bypass crashed
  at frame 2014. Discard that block. The short recovery launch in
  `ceilrestore` exited cleanly before the bypass and removed the NRO.
* In `loadbench`, six blocks each contained 100 normal frames, 200
  test frames and 100 normal frames. The game continued to submit
  about 826 draws/frame. Suppressing only the final indexed GPU command
  saved 0.735, 0.762 and 0.699 ms of game CPU. Returning early from
  DekoBackend::Draw for indexed draws saved 1.415, 1.494 and 1.356 ms.
  The latter still took 18.233 ms game CPU. Rendering load affects
  game thread service time even when game calls are retained. The
  tests overlap and select different draws. Do not add these savings
  or attribute them to a particular shared hardware resource.

For the intact renderer, `meshscopes` timed nested calls on the game
thread. Alternating 100-frame blocks yielded 870 retained frames per
mode. Average game thread CPU was 19.962 ms with timers and 19.905 ms
without. Wall time was 21.199 and 21.226 ms respectively. The table
uses elapsed time excluding separately timed descendants. It includes
unmeasured children, preemption and waits.

| Scope | Calls/frame | ms/frame |
|---|---:|---:|
| Static mesh 0019D5D1 | 250 | 0.960 |
| Skinned mesh 001B87CB | 68 | 0.786 |
| Static material dispatch | 248 | 1.794 |
| Skinned material dispatch | 109 | 0.613 |
| Indexed wrapper 00269BD9 | 754 | 0.135 |
| State flush 00264604 | 754 | 0.689 |
| Indexed HLE 0042F500 | 754 | 0.368 |
| Draw recording across all draws | 826 | 0.383 |
| State recording across all draws | 826 | 0.962 |
| Outside these scopes | | 14.510 |

### Recompiler cost and shared LLVM optimization

`ceilingrun/context.py` groups the older five-option `tripdeep` capture
by instruction and owning function. Of 15,271 samples, 1,756 touched
the register context across 525 functions. Scaling by frame wall time
gives 2.52 ms of exposure, with only 0.49 ms in the top ten. Covering
even 1 ms requires 40 functions, assuming perfect removal. Guest
memory accounted for 4,657 samples across 660 functions, including
necessary game data. Stack candidates account for roughly 2.05 ms
within that set. These are sample weights, not achievable savings.

The `cluster` experiment compiled all 14 hot partitions into a shared
LLVM module, exposing 54 additional weak callees and relaxing 742
private noinline markers. All 30,366 weak aliases matched. Static
instruction count grew from 497,753 to 535,352 while stack memory
instructions fell from 22,409 to 22,280. The `clusterhold` hold
measured 51.565 FPS and 18.799 ms game CPU at 756.84 draws. The prior
`fbfull` hold had 51.603 FPS and 18.770 ms at 756.87 draws. Other
changes separate these builds. Comparing against `meshhold` at 833
draws would overstate the improvement. Keep the existing build.

### Native material and indexed submission trial

Use the union of complete stacks to distinguish time in a proposed
rewrite from time spent in callees it would keep. The last ten rows
rank descendant leaf symbols. Nested targets and recursive calls
contribute once per sample.

```sh
python3 switch/tools/profile_scope.py out/goal720/tripdeep \
    0019651E 001A1B95 00269BD9 001C5436 00278534
```

These five functions together accounted for 2,381 inclusive samples
(3.410 ms) with only 105 self samples (0.150 ms). Separately, the
multi-pass material function 0027363C accounted for 3.162 ms inclusive
and 0.143 ms self. Rewriting callers while keeping all their children
offers little direct leverage. The 3.260 ms in descendants is spread
across recording, flushing, memory copies, synchronization and other
work. No one descendant accounted for 1 ms self in this group.

The prototype in `out/goal720/chain/gen.py` implements both section
layouts and inlines the complete common indexed helper for its known
target. It also implements the material dispatch and dirty-list update
with fallback for other virtual targets. Both the host and ARM64
differential harnesses passed 50,000 randomized cases each using
stubbed callbacks. These tests cover registers, the guest stack,
device writes and callback arguments. They cannot establish pixel
equivalence or validate callbacks in other missions.

The Lite trial in `chainhold` ran 600 randomized ABBA or BAAB groups
at 825.7 draws/frame. Game CPU averaged 19.7393 ms for the original
and 19.6966 ms for the prototype, saving 0.0427 ms. No group had four
equal draw counts. In the 498 groups where both modes had identical
pairs of draw counts, game CPU went from 19.7301 to 19.6921 ms,
saving 0.0380 ms. Frame wall time was noisy and a change of mode
every one or two frames can carry queued work across boundaries.
No sustained FPS improvement is established. Keep the prototype
out of normal builds. The Lite returned to the loader with 17 of 96
thread slots used. The temporary NRO was absent and the lock released.
