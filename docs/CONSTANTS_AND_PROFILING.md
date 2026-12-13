# Shader constants and profiling overhead

## Renderer

The Lite Lighthouse log at `out/goal720/liteprof/mission.log` shows 704 draws,
2.27 ms of render-thread constant work and 102.3 KiB of constant uploads
per frame in the interval ending at 83.760 s. Game, render and GPU times
overlap. The game thread can still limit FPS after renderer improvements.

The shader cache records a bit per four vertex registers. A skipped group
retains its last uploaded shadow. Switching to a shader that reads it compares
the latest state against that shadow. Relative addressing requires all groups.
The first draw initializes both buffers. Only fixed-function transforms use
the lighting and transform fields from `DrawConstants::wv` onward. The
earlier spread fields remain live for all programs. The GLSL is unchanged.

The light shader in `out/goal720/trace/hot.vert` reads 19 registers in seven
of 48 groups. All five programs in `out/goal720/skintrace/*.vert` use relative
addressing. The host benchmark uses the light shader's footprint and synthetic
writes to one transform register, one palette register and the surface width
per draw. It measures comparison and shadow copies, excluding GPU commands.
Median of seven 300,000-draw runs on one x86-64 CPU, GCC -O2.

| Path | ns/draw | Total bytes emitted | Runs |
| --- | ---: | ---: | ---: |
| Full comparison | 192.48 | 14,405,120 | 900,003 |
| Light shader | 55.45 | 9,605,136 | 600,004 |
| Relative addressing | 136.89 | 14,405,120 | 900,003 |

A separate block-size sweep measured 63.50, 61.49 and 54.78 ns/draw for
16, 8 and 4 registers respectively. Four matches the existing 64-byte SIMD
comparison. These are host measurements. For the Lite use
`CT_ALL_CONSTANTS=1` as control and `0` as candidate, with
`CT_PERF_DIAG=1 CT_CPU_DIAG=1 CT_DYN_RES=1 CT_PROF=0`. Compare steady
windows with equal draw counts and no shader compilation. Check lighting,
skinning, projected textures, menu transitions and goggles for visual changes.

## Profiler

The same log contains two complete stack exports with 38,359 samples and
11,888 distinct paths summed across intervals. Their original begin/end
timestamps span 12.812 and 6.967 seconds. Sorting pointers to the paths
allows the sender to transmit common prefixes once and batch multiple
suffixes per line. The reader accepts old and new captures. Numbered D
lines end with a period to detect truncation. Each hexadecimal record gives
a shared prefix length, sample count and one or more suffix addresses.
A semicolon terminates a record. A record may span lines.

Host replay compared every decoded stack and count with the original.
The C++ timing includes formatting into a log buffer, excluding transport,
averaged over 50 exports of each interval. Bytes include newlines and
exclude timestamp prefixes and begin/end markers.

| Both intervals | Original | Updated |
| --- | ---: | ---: |
| Payload lines | 14,226 | 1,158 |
| Payload bytes | 2,870,941 | 524,729 |
| Formatting CPU ms | 21.93 | 4.76 |
| Python parsing CPU ms, median of seven | 89.36 | 25.19 |

The new sender uses transient sorting storage of one pointer per unique
stack. Only the cumulative histogram retains PC counts. Frame counting
stops after the eighth slow-frame report until the next window.

For the same 48,417-function ELF the old and new generators produced
identical decompressed tables. Timings are medians of three runs.

| Packaging | Original | Updated |
| --- | ---: | ---: |
| Generator wall seconds | 0.89 | 0.13 |
| Generator peak RSS KiB | 35,784 | 24,568 |
| Symbol table bytes | 1,422,640 | 455,925 |
| NRO bytes, same ELF | 38,180,808 | 37,214,096 |

The loader keeps 8-byte offsets and starts instead of 16-byte pointer
records on AArch64, saving 387,336 bytes while sampling. The standalone
writer still defaults to BSYM for existing tooling. The build uses ZSYM
and omits the profiler RomFS with `PROF=0`. Separately, streaming SHA-256
of a 185,125,336-byte ELF reduced peak process RSS for the isolated hash
from 197,536 to 16,964 KiB with identical digest. This does not measure
whole-report memory.

## Reproduction

Use the SDK matching the generated sources. The C++ checks cover all
16,384 opcode, mux and addressing combinations and 20,000 simulated draws
including shader changes. Python discovery runs the transport round trip
and corrupt-input checks with the system zlib development headers.

```sh
python3 -m unittest discover -s switch/tools
for test in test_vertex_constants test_combiner bench_constants; do
    g++ -std=c++20 -O2 -Iswitch/deko3d -I"$SDK/runtime" \
        "switch/tools/$test.cpp" switch/deko3d/nv2a_glsl.cpp -o "/tmp/$test" &&
        "/tmp/$test" || exit 1
done
```

## Switch Lite gameplay check

On Lighthouse at fixed 1280×720, the median of eleven two-second reports
after 25 seconds was 708 draws with full comparisons and 709 with shader
masks. Constant processing fell from 2.20 to 1.34 ms per frame and render
draw work from 10.15 to 9.19 ms. The median reported frame time stayed
at 20.87 and 20.89 ms respectively. The corresponding p90 values were
21.39 and 22.09 ms. This saves render CPU time without a demonstrated
frame rate or pacing gain. A separate call-chain run decoded 36,844
samples across two intervals with zero drops.
