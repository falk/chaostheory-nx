# Single-player Switch recompiler settings

The pinned SDK helper uses Python 3.11 or newer. It generates an overlay in
`out/sc3-switch.toml`, keeping the original `config/sc3.toml` intact. The
Docker builder compares the overlay on each build, including a hash of the
native sources used to identify replacement functions. For manual builds,
rerun `switch/recomp.sh` after changing those sources or the SDK.

See [SC3 hot calls](SC3_HOT_CALLS.md) for the current default call optimizations,
the baseline build switch and the separate mesh culling experiment.

The Switch defaults enable call summaries, flag liveness and inline REP.
New USA single-player configurations also retain proven-preserved registers
at two measured callers. Existing configs keep their own caller lists.
To test leaf inlining, set `inline_leaf = true` under `[xbe]` in
`config/sc3.toml` and regenerate. Set `inline_load_leaf = false` alongside
it to restrict the experiment to returns and register or immediate moves.

## Earlier SDK leaf inlining experiment on Switch Lite

The same quick restart and scripted inputs ran at fixed 1280×720 on handheld
clocks of 1020 MHz CPU, 460.8 MHz GPU and 1600 MHz memory. Each run used a
private test launcher with restart data in RomFS. The normal build does
not include that launcher or the data. Two-second reports ending between
28 and 60 seconds give the following frame-weighted means. FPS is total
frames divided by elapsed time.

| Translation and build | Frames | FPS | Title busy ms | GPU ms | Worst ms |
| --- | ---: | ---: | ---: | ---: | ---: |
| Existing tuned config | 1540 | 47.93 | 20.86 | 18.51 | 27.61 |
| Add leaf inlining | 1533 | 47.73 | 20.96 | 18.38 | 27.78 |
| Add leaf inlining and graphics O3/LTO | 1533 | 47.64 | 20.99 | 18.31 | 28.48 |

The existing config already had summaries, flag liveness, inline REP and the
two caller hints. With that input the new defaults reproduce the baseline
translation byte for byte. The experiment inlined 1,845 calls. One run per
variant gives no evidence of an FPS gain, so inlining stays opt-in and
graphics compiler flags stay unchanged. Both CPU and GPU exceed 16.67 ms.
