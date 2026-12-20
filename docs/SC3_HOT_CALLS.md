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
* For a baseline, run `CT_HOT=0 docker/build.sh`. With a native build, set
  `CT_HOT=0` for both translation and compilation.
* `MESH_CULL=1 docker/build.sh` additionally skips selected static meshes
  when the world-space box and sphere both clear the same side plane.
  This is experimental. Check shadows and reflections in other missions
  before considering it for the default build.

## Offline checks

```sh
python3 -B switch/tools/test_pass_esp.py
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
