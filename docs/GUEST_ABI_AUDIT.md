# Guest ABI audit: evidence and remaining proof

The proposed ordinary-indirect-call MSVC contract remains a plausible target,
but this audit does not prove it. No ABI-based synchronization reduction is
enabled. The frozen gameplay hardware package remains unchanged.

The generated code contains real incoming-XMM dependencies. For example,
SC3 `0x20CE00` stores incoming `xmm0` at `[eax+0x204]`; BLACK `0x13E00`
stores it at `[eax+0x2F0]` and returns. These are memory effects, not merely
preserved upper lanes. The existing summaries retain their input dependencies.
Such direct/internal helpers must remain distinct from an ordinary indirect-call
contract. The absence of `__vectorcall` alone does not establish the convention
of every entry inside these binaries.

The exploratory script looks for an immediate pointer stored to guest memory,
whose destination data begins with at least three consecutive known function
addresses. Those are **constructor-vtable candidates**, not a complete or
formally classified indirect-target set. Pointer runs are capped at 256 entries.
XBE `.rdata` and `.data` can carry the executable flag, so that flag is not used
to discard pointer-bearing sections. Raw integers matching code addresses in
`.XTLID` ordinal tables and DSP/image data are excluded from this classification.

| Audit result | SC3 | BLACK |
| --- | ---: | ---: |
| Explicit incoming-XMM stores in straight entry prefixes | 24 | 76 |
| Constructor-store vtable candidates | 1,466 | 476 |
| Unique targets in those candidates | 6,127 | 1,802 |
| Prefix incoming-XMM candidates among those targets | 0 | 0 |
| Prefix incoming-EAX memory-address candidates among those targets | 0 | 0 |
| Existing summaries classify no XMM input | 1,425 | 838 |
| Existing summaries classify nonvolatile GPRs preserved | 1,191 | 752 |
| Existing summaries have a known stack delta | 1,351 | 817 |
| Existing summaries satisfy all three classifications | 1,166 | 739 |

The prefix scan starts at each actual guest entry. A generated body may contain
shared code laid out before that entry and begin with a goto; inspecting the
first emitted instruction instead gave a false EAX-input candidate for BLACK
`0x19E920`. The corrected scan stops at the first branch, call, return or
synthesized transfer. It does not analyze later paths or callees, and its XMM
heuristic is not lane-sensitive. Zero prefix matches therefore does **not**
prove zero inputs throughout these functions. Existing conservative summaries
also reflect unknown indirect callees and saved-frame uncertainty; their failure
to establish preservation is not itself an ABI violation.

The existing SC3 **emulator** interval report contains 2,097,152 dispatches.
Its retained rows represent 1,273,708 calls to 46 distinct targets; 1,168,879
of those represented calls, to 43 targets, lie in the constructor-derived set.
That is about 92% of represented calls, or 56% of the full dispatch denominator.
Rows omitted by the report cannot be filled with zero. This does not establish
the hardware gameplay call mix, complete target coverage or XMM input behavior.

The earlier ABI observer saw no nonvolatile-register violations across
51,642,368 normal indirect returns in its emulator run. It did not check XMM
input usage, ordinary direct calls or every possible target. The two audits are
consistent with investigating a classified virtual-call contract, while leaving
its full safety and benefit unresolved.

Reproduce the current read-only audit from the workspace root with
`python3 out/arm64-review/abi_domain_audit.py`. Inputs are the generated trees
`out/frame-escape-sc3` and `out/frame-escape-black` from SDK `4bc7b46`, their
summaries, both original XBEs and the existing interval report. Source/image
hashes, detailed candidates and limitations are in
`out/arm64-review/abi-domain-audit.json`; entry-position regression checks and
script/report hashes are in `abi-domain-audit-validation.json` beside it.
Superseded draft reports are archived in `abi-draft/` and are not authoritative.

The next ABI implementation needs full-path and interprocedural input reasoning
or a checked target contract, plus exceptions for entries outside that contract.
It must retain real direct-helper input dependencies and check indirect stack
cleanup. The prepared stock-clock heavy-Lighthouse run remains the practical
next step for deciding how much gameplay time this work could recover.
