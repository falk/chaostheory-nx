# chaostheory-nx

An unofficial Nintendo Switch port of the original Xbox version of **Tom Clancy's Splinter Cell: Chaos Theory** (2005), made by static recompilation with a native deko3d renderer.

It is built on [Xbox XBE Recomp](https://github.com/TGP482/XboxXBE-Recomp), the same way as the [BLACK](https://github.com/falk/black-nx) and [Burnout 3](https://github.com/falk/burnout3-nx) Switch ports: the game's x86 code is translated to C++ ahead of time, the Xbox kernel, XDK and Direct3D 8 are provided by the runtime, and the NV2A draw state goes to the Switch GPU through deko3d.

The Switch build uses [falk/XboxXBERecomp](https://github.com/falk/XboxXBERecomp) at the commit in `switch/tools/recompiler.cmake`. Run `switch/recomp.sh` again after changing the pin.

The build uses the [SDK fork](https://github.com/falk/XboxXBERecomp) pinned in `switch/tools/recompiler.cmake`.

> [!NOTE]
> This project does not include any game files. You need the files from your own legally acquired copy of the game, the **USA** release.

> [!WARNING]
> Early. It boots to the menus and into the first mission under Ryubing (Ryujinx), and console profiles have been captured. A controlled stock-clock hardware performance comparison remains pending. See [Status](#status).

## Status

- Platform layer, renderer, sound and build scripts carried over from the Burnout 3 port. Native rewrites (`src/game/hot_tarray.cpp`): the TArray pointer search (four slots per NEON compare), AddUniqueItem's search and UObject::IsA, the top game functions of an emulator profile; `EXTRA_CXXFLAGS=-DCT_VERIFY_HOT docker/build.sh` runs the original after each call and logs any difference (none over a mission start). `src/game/hot_match.cpp`: the wildcard match a level load runs against every package name. `src/game/hot_zlib.cpp`: the saves' compress2 and uncompress by the host's zlib. From the first console mission profile (the game thread about 25 ms of a 26 ms frame, flat): `src/game/hot_coords.cpp`, the FVector-by-FCoords transforms (TransformVectorBy, TransformPointBy, FCoords::operator*=; their x87 leaf was the top function at 9% of the game thread with its wrappers), `src/game/hot_ftol.cpp` (_ftol2) and `src/game/hot_vec.cpp` (SafeNormal, appSqrt, FMatrix times FPlane, FMatrix::Determinant and an absolute dot product); none differs from the original over a mission run under `CT_VERIFY_HOT`. From the same profile's next candidates: `src/game/hot_box.cpp`, FBox::TransformBy (its eight FMatrix-by-FPlane corners inlined) and the plane tree walk that gathers the leaves a box touches (its absolute dot product inlined, the leaves added by the game's AddUniqueItem), and `src/game/hot_state.cpp`, the render state flush every draw runs (the dirty render and texture stage state lists, streams, indices and shader, each library call made as the original makes it); none differs over a mission run under `CT_VERIFY_HOT` either. From a steady stretch of the third console profile: `src/game/hot_lzo.cpp`, the LZO1X decompressor the game runs on its data blocks whenever the block in use changes (copies that cannot overlap made as one memcpy), and `src/game/hot_script.cpp`, FFrame::Step (each GNatives slot keeps its target's host function, so a script native no longer looks up the per-byte dispatch table) and TFieldIterator<UProperty>::operator++ (UObject::IsA inlined); the TArray pointer search now tests sixteen slots at a time, and the plane tree walk prefetches a node's children while it works out the node's plane. None differs over a mission run under `CT_VERIFY_HOT`. From the console's mission profile after those: `src/game/hot_level.cpp`, the comparison the collision queries sort their actor lists with (a tie of the three keys went to the actor's index in the level, a linear search of every actor, twice a comparison; now each sort searches once per actor) and the level tick's actor loops (each actor's flags were a cache miss: the tick calls ask for the lines of the actors a few places on). None differs over a mission run under `CT_VERIFY_HOT`.
- Under Ryubing: ESRB and logo screens, the title, profile creation, the menus, the briefing and loadout, and the first mission (01_Lighthouse) in play, with sound.
- Films (`src/game/bink.cpp`): the game's Bink library is replaced by FFmpeg's Bink decoders (devkitPro's `switch-ffmpeg`): the intros, the teaser, the menus' moving backgrounds, the briefing portraits and every mission's loading film, with their sound (the surround tracks folded to stereo when the output is stereo). The file is read by the port, not by libavformat, whose socket layer crashes Ryujinx at the first file open. A film's thread decodes ahead; `CT_SKIP_FILMS=1` skips them all.
- Utility drive copies (`src/game/hooks.cpp`): the game reads mission files from copies on `z:` that nothing writes here, so they are read from the disc (opens that read only; the game also refreshes the copies, and a redirected create once cut the disc's own sound banks to nothing). `z:\Default\LMaps` (the streamers' `<map>_tex.bin` and `_sm.bin`): without it the mission start waits forever. `z:\Default\Sounds` (the sound engine streams only banks on the hard disk): without it the mission's ambience and voices were silent and every sound voice leaked a DirectSound stream, about six a second, the mixer's load climbing with them.
- Renderer: B8G8R8A8 vertex elements are read as R8G8B8A8 and swizzled in the vertex shader, as Ryujinx ignores the attribute's BGRA bit (every menu quad of Chaos Theory had zero width there).
- The game is two images, both XDK 5849 (the build the SDK has signatures for): `default.xbe` ("Splinter Cell-CT vs", the boot image and versus) relaunches into `sc3.xbe` ("Splinter Cell-CT", single player and co-op). Single player is the target, so there is one NRO, `chaostheory.nro`, built from `sc3.xbe`; it starts at the title and skips `default.xbe`. The game relaunches itself at each mission start, and `switch/headless/relaunch.cpp` chains back into the same NRO (the exit runs on the main thread, as hbloader unloads the NRO under it).
- `src/game/unreal.h`/`.cpp`: Unreal object lookup by hashed name, from the Double Agent port. Its object layout is not yet checked against Chaos Theory.
- Goggles (D-pad up, then left/right to change mode): night vision, thermal and EMF all render. Thermal was flat blue until full screen passes stopped taking texture coordinate derivatives inside a per-pixel branch (undefined, NaN under Ryujinx).
- Pause menu under Ryubing: restart (in place, no relaunch), quick save (with its thumbnail), load and quit (a relaunch back to the solo menu) work. Versus launches `sc3_adv.xbe`, which is not ported: the launch is refused and the game stays in its menu; co-op is a menu of `sc3.xbe` itself. Leaving for the dashboard returns to the Homebrew Menu (to sphaira when it is installed), through the main thread as a relaunch does.
- The disc is read only, as on the console: in the disc's folder nothing is created, cut, renamed or removed (the game tries its `.ini` and a `Save` folder there; the console refuses them too).
- Pointers the D3D lock hands out in the write combined view (`0xF0000000` up) are moved to the contiguous view, as Horizon may keep that view's pages apart (Ryujinx does): the film pictures, the loading screen and the save thumbnail are written through it.
- Render targets that are swizzled textures are read back to the CPU in Morton order (the save thumbnail is drawn into one).
- The Xbox Live entries in the menus stay and answer "not initialized"; the title bar reads "sign-in failed" after the boot's automatic sign-in (no network).
- Next: run the matched baseline/candidate hardware comparison described in [the profiling notes](docs/PROFILING.md). Existing emulator checks do not establish a Switch performance gain.

## Installing

1. Build `chaostheory.nro` from your own copy of the game (see [Building](#building)). No builds are distributed.
2. On the SD card, make this layout:
   ```
   sdmc:/switch/chaostheory/chaostheory.nro   sc3.xbe, single player
   sdmc:/switch/chaostheory/game/             the game disc's files: sc3.xbe and all the folders (the deu, esp, fra and ita
                                              language folders and VideosPal can be left out for English NTSC; Videos
                                              and Screens are needed for the films and loading screens)
   ```
3. Start it from the Homebrew Menu opened through a game (hold **R** while launching a game). Applet mode (the Album) does not have enough memory.

The game makes `hdd/` (profiles and saves) and `shaders/` (the shader cache) next to the NRO on first run.

### Options

You can put lines of the form `NAME=value` in `sdmc:/switch/chaostheory/env.txt`. When launching over `nxlink`, pass them as arguments instead.

| Option | Effect |
| --- | --- |
| `XBE_PERF_STATS=1` | Enable periodic frame, GPU, audio and clock reports. Off by default. |
| `CT_PERF_DIAG=1` | Enable the same reports plus detailed draw capture statistics |
| `CT_CPU_DIAG=1` | Opt-in game/render CPU service-counter intervals every two seconds, without sampling; invalid intervals are marked unavailable |
| `CT_ZERO_COPY=0` | GPU reads and draws guest surfaces through copies, not in guest RAM (an A/B switch for rendering bugs) |
| `CT_RT_COMPRESS=0` | Render targets without the GPU's framebuffer compression (an A/B switch for rendering bugs) |
| `CT_ZCULL=0` | No depth and stencil cull (zcull); the emulators have none (an A/B switch for rendering bugs) |
| `CT_RCP_CLAMP=1` | Vertex shader reciprocals (RCP, RSQ) clamped to the largest float rather than infinity; every vertex shader is compiled again once (an A/B switch for rendering bugs) |
| `CT_SAFE_SCHED=1` | Every shader instruction waits for all six dependency barriers and stalls the maximum before the next, operand reuse hints dropped: the GPU's issue order no longer depends on the Maxwell scheduling data UAM computed, which Ryujinx ignores (an A/B switch for console-only rendering bugs; slow, the shader cache stays valid) |
| `CT_DYN_RES=<0.75-1>` | A fixed render scale in place of the dynamic one (which goes down to 0.75 when the GPU is busy) |
| `CT_FB_DRAW=0` | The copy of a render target that a draw samples while drawing into it (the glow's up steps, the glow composite onto the scene, full screen effects reading the scene) blitted by the 2D engine, as before, rather than drawn by the 3D engine; the barriers around it are the same either way (a GPU time A/B switch; the picture stays the same) |
| `CT_LIGHT_BARRIERS` | Mode 3 (single-player default) orders 3D access to square BGRA8 images of 16, 32, 64, 128 or 256 pixels per side with a fragment barrier and texture cache invalidation. Mode 0 uses full barriers. Mode 1 uses fragment barriers for all 3D hazards. Mode 2 also forces 3D feedback copies. Copy engine and blit hazards always use full barriers. |
| `CT_ALL_CONSTANTS=1` | Compare the full vertex and draw constant buffers on every draw for visual and timing comparisons. The default skips blocks the shader cannot read. |
| `CT_UNUSED_STAGES=1` | Textures of stages the pixel shader does not read are uploaded, checked and copied as before, rather than left unbound (an A/B switch for rendering bugs) |
| `CT_ANISO=<1-16>` | Anisotropic filtering forced on mipmapped textures, default 4; 1 leaves the game's filtering (a GPU time A/B switch, changes the picture) |
| `CT_GLOW_TAPS=<1-8>` | At most this many taps per axis where a pass shrinks the upscaled scene (the glow's first step, 3 by default at 720p and 540p); 2 is about twice as fast there (a GPU time A/B switch, changes the glow) |
| `CT_GLOW_FAST=<0-2>` | The glow's first step (the pass shrinking the upscaled scene, a box of taps per texture stage): `2` (default) writes each box's taps out in the shader, so the GPU has them all in flight at once, and lets a stage that samples the point stage 0 samples take stage 0's result (the game gives its four stages offsets of a few thousandths of a texel, so they all read one point, as on the console); `1` the taps written out alone; `0` loops over the taps in every stage as before (a GPU time A/B switch; the picture stays the same) |
| `CT_CENTRE_DB=<dB>` | Level of the centre channel (the game's dialogue) in the stereo mix, default 0 (try -3 for the usual fold) |
| `CT_PROF=1` | Sampling profiler of the game thread (`2`: every guest thread; `CT_PROF_HZ` its rate, default 1000; `CT_PROF_SLOW` the slow frame in ms, default 18). Function names come from the symbol table built into the NRO |
| `CT_RENDER_DIAG=1` | Per-draw render diagnostics and render-target dumps (each with its alpha channel as a grey `_a.tga`) |
| `CT_SKIP_FILMS=1` | Skip every film (the loading screens then show no film) |
| `CT_RUN_SECONDS=<n>` | Back to the Homebrew Menu (sphaira when installed, `CT_NEXT_NRO=<path>` another) after n seconds, for unattended runs |
| `CT_ALPHA_GUARD=1` | A draw that writes alpha alone also blends its colour as ZERO, ONE, so a colour write mask the GPU did not honour still leaves the colour as it was (an A/B switch for rendering bugs) |
| `CT_VERIFY_STATE=1` | The render thread's capture checked on every draw: the state the marked pieces sent against a full comparison (with the raw capture, the render thread's state against a full copy sent with each draw), and each resource header's copy and last use against the maps the capture used before; differences are logged with the totals every 300 frames (`state check`, `resource check`), 0 expected (slow) |
| `XBE_SHA_INSTRUCTIONS=0` | The saves' signatures (SHA-1 over each 2.5 MB save) by C rounds, as before, rather than the CPU's SHA-1 instructions (a CPU time A/B switch; the same signatures) |
| `XBE_FILE_TRACE=1` | Every write, resize and rename of a file the title writes is logged (`files: write`); each written file's writes, bytes, host requests and host time are logged when it is closed either way |
| Debug menu (hold **−**, press **d-pad down**) | The renderer's switches flipped live, no new NRO per test (`switch/deko3d/debug_menu.cpp`). Up and down choose, left, right or **A** change, **B** (or the combo again) closes; the game sees no input while it is open, and a short tap of **−** alone still reaches it. Items, from the env values at start: zcull (the queue is made again), RCP clamp (vertex shaders compiled again), render scale (dynamic, fixed 1.0 or 0.75), light barriers 0/1/2/3, 3D feedback copy (`CT_FB_DRAW`), glow taps, glow shrink (`CT_GLOW_FAST` 0/1/2), anisotropy, alpha guard; draw skips: alpha-only writes (mask `0x01000000`), lit passes (DST_ALPHA, ONE), multiply passes (DST_COLOR, ZERO), the glow chain (its 256 to 16 square targets and the draws sampling them); alpha-only draws writing RGB 0; the stamp fix (the bound targets' render stamped again right before each draw, on by default; off for an A/B); a full barrier before every draw (a brute-force sync test); the periodic trace and shots-file shots on or off; dump every render target down to 16x16 now (with the `_a.tga` alpha, one frame); the `CT_RENDER_DIAG` trace of one frame. `CT_RT_COMPRESS`, `CT_ZERO_COPY` and `CT_SAFE_SCHED` are written to `env.txt` (its other lines kept) for the next launch; arguments passed over `nxlink` still win. A readout shows frame and GPU ms, draws per frame and the render scale; every change is logged as `debug menu: <item> = <value>` |
| `CT_DIAG_MAGENTA=1` | Every fragment and clear in magenta: tells missing geometry from colour or presentation |
| `XBE_PIN=guest[:<core>]\|split[:<core>[,<prio>]]\|off` | Guest thread placement: guest (default, core 1) runs every guest thread on one core; split runs the game thread alone on its core and the others on the rest; off leaves libnx's placement |
| `XBE_PRIO=sliced\|xbox\|off` | Guest thread priorities: sliced (default) keeps Xbox priorities above normal and time-slices normal and below, as the Xbox does; xbox runs each at its own level without time slices; off puts all at one level |
| `XBE_MEM_BLOCKS=0` | Map guest memory in 1 MB chunks, mostly on 4 KB pages, in place of the default 2 MB blocks (a few MB less memory, more CPU time per frame) |
| `CT_CODE_BLOCKS=1` | Experimental: at launch the program moves its own code to 2 MB pages, where the homebrew loader maps it on 4 KB ones. Only as a launch argument, not from `env.txt`. Needs about 40 MB of memory |
| `XBE_PAD_SCRIPT=<file>` | Scripted presses on port 0 (`switch/headless/switch_input.cpp`), for runs with no controller |
| `XBE_THREAD_DUMP=<n>` | Every n seconds, each guest thread's call site and the code addresses on its stack |

## Building

The game's code is translated from your own `default.xbe` and `sc3.xbe` at build time. This repository and the build tools contain no game code, so every build needs your copy of the game.

### With Docker

```sh
mkdir -p assets
cp /path/to/your/game/{default,sc3}.xbe assets/   # from your own USA disc
docker/build.sh                                   # -> out/switch-deko/chaostheory.nro
```

On the first run this writes `config/game.toml` and `config/sc3.toml` (`switch/symbols.sh`), recompiles both images into `generated/` and builds `chaostheory.nro` from `sc3.xbe`. `PROF=0 docker/build.sh` leaves the profiler out; `EXTRA_CXXFLAGS` is passed on too.

Default builds leave SD logging off, even when the sampler is available.
Use `DEBUG=1 docker/build.sh` or `PROFILE=1 docker/build.sh` to log automatically.
An explicit `PROF=1` also enables logging. The same flags work with `switch/build.sh`.
At launch, `XBE_SD_LOG=1` saves a log under `logs/` and `XBE_SD_LOG=0` disables SD logging.

### Run under Ryubing

`switch/ryubing.sh` copies `chaostheory.nro` into the emulator's SD card (`~/.config/Ryujinx/sdcard/switch/chaostheory/`, the disc's files in `game/` there) and runs them through kisak-switch-v2's `run-ryubing-until.sh` (Xvfb, NVIDIA Vulkan, the shared emulator lock). Ryujinx has no loader to chain to, so when the game relaunches (each mission start) the script starts the NRO again; it reads `hdd/launch.bin` as on the console. `pad-<n>.txt` in that folder becomes `pad.txt` for launch n, and screenshots (`shots` holding N: every N frames) go to `out/ryubing/shots-<n>/`.

```sh
switch/ryubing.sh -n 2 -t 300   # the title and menus, then the relaunch into the mission
```

### Run over the network

Open the Homebrew Menu, press **Y** for the netloader, then:

```sh
$DEVKITPRO/tools/bin/nxlink -a <switch-ip> -s out/switch-deko/chaostheory.nro XBE_PERF_STATS=1
```

The game files still need to be on the SD card. `-s` prints the game's log in your terminal.

## Layout

| Path | Contents |
| --- | --- |
| `config/game.toml`, `config/sc3.toml` | Recompiler configuration of each image: functions, partitions, hooks (written by `switch/symbols.sh`) |
| `src/game/` | Game hooks, the Bink film player and native replacements for hot functions (`hot_*.cpp`) |
| `src/d3d/` | Direct3D 8 for the inlined XDK code and the render thread |
| `switch/deko3d/` | The deko3d renderer: NV2A shader translation, shader cache, draw state |
| `switch/headless/` | Switch platform layer: entry, input, audio, clocks, profiler |
| `docker/` | The Docker build environment and `docker/build.sh` |
| `switch/tools/` | Recompiler build, profiler symbol tools and reports |
| `switch/ryubing.sh` | Runs under Ryubing, chaining the images |

## Credits

- [Xbox XBE Recomp](https://github.com/TGP482/XboxXBE-Recomp), the recompiler and runtime this is built on.
- [SCDA-XBERecomp](https://github.com/TGP482/SCDA-XBERecomp) (TGP482, Joshhhuaaa, MIT), the Double Agent port: the Unreal object helpers in `src/game/unreal.*`.
- [deko3d](https://github.com/devkitPro/deko3d) and [UAM](https://github.com/devkitPro/uam) from devkitPro, the GPU API and shader compiler. [libnx](https://github.com/switchbrew/libnx).
- [XenonRecomp](https://github.com/hedge-dev/XenonRecomp), [Zydis](https://github.com/zyantific/zydis) and [toml++](https://github.com/marzer/tomlplusplus).
- Tom Clancy's Splinter Cell: Chaos Theory is © Ubisoft. This project is not affiliated with or endorsed by Ubisoft.
