# What BLACK and Crimson Skies suggest for Chaos Theory

For the 720p60 target, see the [fixed 720p OLED measurements](OLED_GAME_THREAD_PROFILE.md).
The GPU and game CPU both exceed budget there. At 540p, start with the game
thread. The [warmed hardware profile](PERFORMANCE_CONTEXT.md)
puts median CPU time near 20.10 ms, about 3.43 ms over budget at 60 FPS.
A separate [older capture](PROFILING.md#recovered-run15-hardware-frame-breakdown-2026-10-30)
shows very little waiting on graphics. See the fresh Lighthouse baseline below for the measured split.

## BLACK

In the report at 163.85 s in `BLACK-XBERecomp/out/headroom/lite/run.log`,
32 heavy frames averaged 17.63 ms game CPU and 565 normal frames averaged
11.09 ms. The profiler estimates the following self times from wall samples.

| Function | Normal ms/frame | Heavy ms/frame |
| --- | ---: | ---: |
| Push-buffer Walk | 0.362 | 1.786 |
| ParticleBatch | 0.811 | 1.599 |
| Threaded::Header | 0.489 | 0.485 |
| Threaded::SendState | 0.197 | 0.452 |

Header handling costs time in both groups. Push-buffer processing and particles
stand out on slow frames. Sampling includes waits and the heavy group is small.
This comparison identifies leads, without measuring the gain from BLACK's
specialized quad packing or particle changes in cd7f694.

BLACK's profiler groups by game CPU time. Chaos Theory's `ct_prof.cpp` logs
up to eight individual slow frames per interval, triggered by wall or CPU time.
Keep the single-swap and valid-counter filters. Group all eligible frames by CPU
time and report wall-only misses separately. Choose a threshold that splits the
warmed workload, since 16.67 ms may put almost every frame in one group.

## Crimson Skies

From the sibling Crimson Skies repository, run
`python3 out/cpu/report.py cpubase cpuA cpuB`. The 6–22 s window uses eight
intervals per run from the final chained instance, with handheld clocks of
1020/460.8/1600 MHz for CPU/GPU/memory. Values are means of interval means.

| Run | Draws/frame | GPU ms | Title busy ms | Capture ms |
| --- | ---: | ---: | ---: | ---: |
| cpubase | 1059.8 | 9.805 | 11.246 | 1.730 |
| cpuA | 1061.1 | 9.810 | 10.904 | 1.664 |
| cpuB | 1059.4 | 9.805 | 10.506 | 1.379 |

Capture fell 0.351 ms (20%) from base to B and is included in title busy time.
The logs do not isolate one optimization. Avoid comparing base to B in the
27–74 s window because draw counts fall from 776 to 672. The SDK's
`runtime/gpu/render_thread.cpp` prefetches changing resource headers and table
buckets before state processing and keeps collision handling outside the common
lookup path. Bound guest headers can change contents at the same address.

## Chaos Theory experiments in priority order

1. Measure the broad scene and level-tick branches described in
   [performance context](PERFORMANCE_CONTEXT.md). Count visits by pass and
   simulation ticks per present. Compare CPU groups at similar draw counts.
   Even a repeat of Crimson's absolute capture saving would cover only about
   a tenth of the historical CPU gap.
2. Count redundant setters. In `src/d3d/d3d8.cpp`, deferred state already
   compares before marking. Test marking only changed words in `SetComplex`
   and `D3DDevice_SetTextureStageStateNotInline`. The latter currently marks
   the whole stage. Preserve guest W32 writes even when the host mirror matches.
   Keep the device lock unless all callers are proven single-threaded here.
3. If capture is significant, test prefetch and a separate slow lookup path
   independently. Target `SendResources` and `uses_.Get` in the default raw
   path in `src/d3d/render_thread.cpp`. It already skips repeated last-use
   updates per slot and batch. Preserve header rereads, short-header bounds,
   and batch tracking. A change only to `Header` misses the default path.

Use separate correctness runs with `CT_VERIFY_STATE=1`. For timing, alternate
baseline and candidate on the same console with sampling and verification disabled.
Match camera, clocks, resolution, draw counts and warmed shaders. Compare game
CPU, capture per draw, waits and frame p90 alongside median frame time.

## Grey Switch Lite baseline, 2026-12-12

Lighthouse, Normal, via Solo → Load Game → Mission. Leave the camera at the
opening beach. The progress slots were empty. The mission created its usual
autosave before gameplay. This is a new baseline for that view. No old
heavy-area comparison or optimization A/B was attempted.

Handheld clocks were 1020/460.8/1600 MHz CPU/GPU/memory. Dynamic resolution
settled at 960×540 for every report in the window. Sampling and extra GPU pass
timing were off, paired thread CPU counters were on. No shader compiles occurred.
The 39–101 s selection retained 30 complete intervals from 39.199 to 99.670 s.

| Metric | Measurement |
| --- | ---: |
| 2,943 frames / 60.471 s elapsed | 48.67 FPS |
| Mean elapsed time per frame | 20.55 ms |
| Frames above 17.5 ms | 2,943 / 2,943 |
| Game thread CPU | 19.92 ms/frame (96.96% of one core) |
| Render thread CPU | 11.51 ms/frame |
| GPU | 15.43 ms/frame |
| Title waits for renderer / GPU | 0.00 / 0.00 ms at log precision |
| Capture wall time | 1.42 ms/frame |
| Draws | 707/frame |

The renderer's rounded interval rates yield 48.83 FPS. Use the full elapsed
counter interval for the headline rate. Both CPU counters covered the same
frames with zero invalid intervals. CPU and GPU overlap. Game CPU alone exceeds
16.67 ms by 3.26 ms. Even eliminating the entire measured capture time would
leave a deficit. Prioritize broad game-thread work in this scene.

The build used current port sources, the SDK and generated baseline from
`out/hardware-gameplay-20261029`, and BLACK's matching UAM revision and patch.
A test-only relaunch path kept the installed NRO separate. The test NRO SHA-256
is `31865bc8c73422ff21d3ea859bc40887b2188d6007fde8860bd4d3b41ee231c3`.
Local evidence in `out/nxlink/` includes the NRO, ELF, launch script, endpoint
screenshots, mission.log, timing.json and cpu.json. Recompute with
`bash out/nxlink/analyze.sh`. The final mission log SHA-256 is
`a3a9104fabc5d8ce6deedf26bcb3344a2d8c31affba281233cd2a2810ca1274f`.
