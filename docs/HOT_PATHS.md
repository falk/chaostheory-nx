# Hot-path optimization checks

The native container search uses NEON to compare sixteen 32-bit entries per
iteration on Switch. A hit now selects its first matching vector/lane directly
from the comparison masks, without loading that block again. The miss loop has
no host stack spills or helper calls. Its scalar tail never reads past the array.

`AddUniqueItem` searches once, then enters the game's existing append helper on a
miss. The original growth/reallocation code still runs, and the saved registers,
return addresses and stack bytes match the generated function. This removes a
duplicate search; a series of unique inserts still performs linear membership
searches and can take quadratic total work.

Wildcard matching uses an iterative latest-star retry instead of recursive
backtracking. It preserves the game's literal `?`, case folding and slash rules.
It uses constant stack space and avoids exponential exploration; retrying a long
literal suffix can still take O(pattern length * name length) work.

The texture-state flush explicitly divides by constant 8 or 16. The Switch GCC
build emits signed shifts/corrections instead of a hardware divide per node.

## Differential tests

Run from the repository root, using the SDK and generated output of the build:

```sh
python3 switch/tools/test_hot_paths.py --sdk out/cfd-sdk --generated out/cfd-gen --sanitize
python3 switch/tools/test_hot_paths.py --sdk out/cfd-sdk --generated out/cfd-gen \
  --out out/hot-path-tests-a64 --cxx aarch64-linux-gnu-g++ \
  --runner 'qemu-aarch64 -L /usr/aarch64-linux-gnu'
```

The host test compares 60,000 short wildcard cases with the old matcher and
checks adversarial multi-star patterns. Search tests cover every lane, tails,
duplicate matches, unaligned inputs, and arrays next to a protected page.
12,000 append cases compare the complete context and memory with extracted
generated guest code, including misses, moved storage and stack aliases. Only
the allocation boundary is stubbed; the generated append/growth bodies run.
If LeakSanitizer cannot run under a traced sandbox, prefix the first command with
`ASAN_OPTIONS=detect_leaks=0`; address and undefined-behavior checks remain enabled.

QEMU exercises the actual AArch64 NEON implementation. Its timing is not a
Switch performance measurement. Likewise, Ryubing can check gameplay and stack
behavior, but speedups need a later stock-clock hardware comparison.

## Deeper stack samples

Enable the existing profiler with these lines in the game's `env.txt`:

```text
CT_PROF=1
CT_PROF_HZ=100
CT_PROF_STACK_FRAMES=128
```

Every report includes average/max sampled native frame-chain depth, how often
the walk hit its limit, and sampled stack usage measured from SP to the top of
its mapped stack region. The normal depth limit remains 12; the configurable
limit is 1..256. These are sampled frame-chain statistics, not exact call counts
or a proof of maximum stack use. Leaf frames, inlining and tail calls affect the
relationship to guest calls. Keep frame pointers enabled.

## Reuse in BLACK and the shared SDK

The `Find32` comparison-mask selection and iterative wildcard algorithm have no
dependency on SC3 addresses. They can be reused in BLACK's native helpers (with
that game's own case-folding rules). The append shortcut is game-specific:
verify the callee, cleanup amount, registers and guest frames before porting.
The deeper profiler walk is title-independent apart from its existing frame
counter/thread-selection integration.

No shared SDK math change is required for these fixes. The existing Clang build
already vectorizes packed square-root translation. A diagnostic ARM reciprocal
square-root estimate plus two refinements differed from the current
`1 / rounded_sqrt` result in 405,770 of 1,000,000 positive finite test inputs.
It is not an equivalent replacement. Any SDK approximation option must be
explicit and separately validate final game results and observable registers.

## Targeted search diagnostics

`EXTRA_CXXFLAGS=-DCT_PROFILE_SEARCHES` adds bounded, cumulative search counts to
the native FindItem/AddUniqueItem wrappers. Normal builds contain no profiling
code. This does not instrument direct Find32 calls inside the sort cache, and
it is separate from CT_VERIFY_HOT. It records guest caller, entry array length,
hit count, length histogram and logical scalar search distance; these are not
NEON load counts or timing measurements. Overflow is reported explicitly.

```sh
python3 switch/tools/search_profile.py mission.log --last-snapshots 8 \
  --json out/search-window.json
```

In one 150-second Lighthouse emulator run, the final eight-snapshot window
(132.089–149.589 seconds) contained 32,768 calls and no dropped data. The two BSP
leaf sites made 10,921 membership searches, with no hits and 692,129 of the
826,777 recorded logical slots (83.71%). Front-leaf arrays averaged 62 entries;
other frequent insertion sites averaged about ten and had roughly 75% hits.
This is not proof that BSP leaves can never repeat. The container follow-up is
parked while broader recompiler costs are investigated; see
[profiling decisions](PROFILING.md). Logs and machine results are under
`out/arm64-review/search-profile-*`.
