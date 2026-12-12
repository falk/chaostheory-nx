# Game-code inspection from the Switch Lite profile

Evidence: out/hardware-cpu-diag-20261030/kit/results/lite-regions-63-123.json.
28,607 difference samples between complete 63.069s/123.069s snapshots.
Matching ELF and 98 guest-function anchors; interval includes warmup/waits.
Percentages below are sampled wall-time shares, not CPU cycles or predicted gains.

## Leading generated functions

- sub_0019D5D1: 368 samples (1.29%), 1,566 generated source lines. Loads
  an object through a caller argument, obtains an interface via virtual calls,
  scales coordinates, transforms temporary vectors, and makes many virtual
  calls. The exact original class/method name is unknown. Relevant game-code
  target: context saves/reloads around virtual calls and repeated object loads,
  with attention to aliasing across calls; hoisting loads blindly is unsafe.
- sub_00235433: 249 samples (0.87%), 2,103 lines. Repeated calls to
  sub_00231367 from an object/interface-driven path. Inspect that shared
  helper and its callers before attempting a whole-function rewrite.
- sub_0020E9A3: 232 samples (0.81%); sub_00238C00: 225 (0.79%). The latter
  loops over an object array, tests flags, and calls numerous per-object paths.
- sub_00236169: 218 (0.76%), 522 lines. Clears object fields, checks flags,
  then traverses an object array with virtual calls and sub_00231B72.
- sub_001C539B: 183 (0.64%). Small fixed six-entry scan, making a virtual
  call at slot 0x78 for each eligible entry. This is already specialized at
  its common indirect target in the generated code; do not blindly replace
  virtual dispatch or cache results across object mutations.

## Hot functions already replaced natively

sub_00040F13 (coordinate composition): 355 samples (1.24%).
sub_003545B0 (_ftol2): 352 (1.23%).
sub_00264604 (dirty render-state/vertex-stream flush): 337 (1.18%).
sub_00039017 (property-field iterator): 221 (0.77%).
sub_00040357 (sqrt helper): 208 (0.73%).
Inspect src/game/hot_coords.cpp, hot_ftol.cpp, hot_state.cpp, hot_script.cpp,
and hot_vec.cpp respectively. Their retained stack/context writes are part
of the differential-equivalence contract; removing them needs proof, not
an assumption that guest stack slots are dead. x87 rounding/precision and
SSE reciprocal-square-root behavior also constrain arithmetic replacements.

## Implications

The profile does not expose one unoptimized leaf big enough to recover the
roughly 3.3ms/frame shortfall. The next code investigation should concentrate
on repeated call/context and object-traversal costs across the leading game
functions, then validate a narrowly scoped candidate against original code.
A prior selective GCC test of sub_001B4077 found no performance gain; do not
repeat it as a new finding. Likewise the rejected raw state-record merge is
not a justified default change. No production change was made in this review.
