Written by: Sonnet 5.5 (2026-12-23), a worker for Product

# Can a tool prove the shipped parser agrees with the table?

Row F3074. Asked by russ, 2026-12-23. Marks: (read) a source read, (measured)
run in lane 113, (inferred) my reasoning, unconfirmed.

## Recommendation

Do not build a proof of the decoder for all lengths and values: of the tools I
read, none takes our C++20 as it is and checks the object we ship, and the two
that might come closest, KLEE and crux-llvm, I did not try (a second LLVM, or
a Haskell build, does not fit ten runs). Today's test stays. The one gap it
documents, a decision on a field value that no `ValueCase` names, is closed
best by a small static check over `dcfs/fuse_wire.cc`, in russ's order of
preference (compile time, sound, gating): every conditional, loop and switch
of the decode path must have a condition built from message sizes, the first
NUL, the opcode, the state and a listed field, or the build refuses; the list
must equal `ValueCase`'s. It holds for all lengths and byte values, and with
the loop invariant the length bound falls away for the decisions (inferred,
not built; about 300 to 600 lines of new Clang code, for C++ that the repo's
engine cannot read today). The measured fallback, an MSan check, is cheaper
today but weaker: see the comparison. Whether the gap is worth either is
russ's call; without them the answer is today's test and nothing.

## What I read of the proof tools (details in the appendix)

- KLEE 3.3 (2026-10-15) supports LLVM 17 to 19, ours is 22.1.8: a second
  compiler, and bitcode, not our object (read, inferred). Not tried.
- CBMC, ESBMC: bounded; ESBMC models the standard library itself, so not
  libc++ as shipped (read). crux-llvm: LLVM up to 23, C++ with a libc++
  bitcode, Haskell build, time limits by default (read). Not tried; the one
  to try if the static rules prove too small.
- SeaHorn, SMACK, Alive2: not fit. angr, BINSEC, Miasm: no soundness claim
  read. Lean 4, Dafny: generated code, typed mapping by hand. All
  source-level tools leave compiler, tool and solver in trust.

## The decisions of the decoder, counted (read from fuse_wire.cc)

Every branch or loop that depends on the message, on paper:

- Inside `ArgReader`: 4. `Prefix` (size left), `Name` (first NUL, via
  `find`), `Data` (size left against a count field), `End` (anything left).
- Outside it: 28 and one 42-way switch. Header: two in `ReadInHeader`, three
  in `DecodeDeviceMessage` (`total_extlen`, the two state checks). The switch
  on the opcode (41 cases and a default). `DecodeInit`: `FUSE_INIT_EXT`.
  `DecodeBatchForget`: size against count times 16, and the loop over count.
  SETATTR: `FATTR_FH` and the 11 tests of `ToAttrChanges`. GETATTR: one flag.
  RELEASE two, FSYNC and FSYNCDIR one each, WRITE one. COPY_FILE_RANGE: the
  width (from the opcode) and a clamp of the length.
- Not decisions on the verdict: casts; `Malformed`'s `StrCat`, whose digit
  loops depend on sizes and values but reach only the text of an EIO.

So 32 decisions and a switch; each depends on a size, the first NUL, the
opcode, the state or one named field. Today's test names these fields; no
check shows there are no others.

## A sound static check: what it must do (inferred; the engine read)

The repo's engine (`tools/fuse_extract/analysis.cc`, 9028 lines, `kinds.cc`
tables) parses with `-std=gnu11` and its kind tables name no C++ node
(`CXX`: one include, read in lane 116 at 1adc80211). Taking `fuse_wire.cc` is
a new tool built on the same discipline, not a small step. It would have to
understand templates (Clang gives each `Struct<T>` body instantiated), member
calls and constructors, references to `reader`, `std::span`, `string_view`,
`std::variant`, `absl::StatusOr` and what `ASSIGN_OR_RETURN` expands to, and
destructors. Two ways:

- Full: dependence analysis over the CFG, byte-offset sensitive, with every
  library function analysed: weeks (inferred).
- Closed list: no dataflow into library code. The check walks the AST of the
  decode functions and refuses any `if`, `?:`, `for`, `while`, `switch`, `&&`,
  `||` or call it has no row for; a condition may name only the reader's four
  checks, sizes, the opcode, the state, and `in.FIELD` of a listed field, a
  local only if its initialiser is also such. Library calls are taken by name,
  each a trusted line: `find('\0')` depends on the NUL position alone, `span`
  and `view` slicing on sizes, `variant` and `StatusOr` construction on no
  byte. Perhaps 25 such lines. A call with no row refuses.

What it gives for all bytes and lengths: no decision outside the list, so the
verdict is a function of sizes, NUL position, opcode, state and listed fields.
BATCH_FORGET's loop: its bound is `count`, fixed by the equality check before
it, and its body (`Load`, `push_back`) has no condition on a byte; a fixpoint
over the loop needs no trip count, so that loop stops mattering to the bound.
What does not fall away without a hand proof: that the comparisons are all of
the forms the finite set covers (size against a constant at most the bound,
first NUL, size against a field). With the decisions listed, that is a
short argument, not a tool result.

## The MSan check, measured

`tools/fuse_extract/decoder_taint_test.cc` on branch `parser-proof-study` (an
experiment, not landed). GETATTR: every args length 0 to 48, all bytes
poisoned but `getattr_flags`, and the header's unique, nodeid, uid, gid, pid:
no report. LOOKUP: all 511 strings over {NUL, a} of 0 to 8 bytes, bytes past
the first NUL poisoned: no report. Four controls end with exit 77; a scratch
refusal on `dummy == 7` failed in GETATTR's case. 3 of 10 Bazel runs; a
decision compiled to a select is not reported, so each op needs a reader of
its result's structure.

## The two checks against today's test

- A refusal on an unlisted value: today's test misses it; MSan catches it on
  the tested lengths; the static check on all lengths.
- Name bytes: MSan cannot poison them (`find` reads all); the static check
  takes `find` by name, a trusted row.
- Lengths past the bound: an argument today; MSan says nothing; the static
  check lists the decisions, and the forms are shown by hand.
- Where it runs: MSan in a sanitizer job (the gate is plain); the static
  check in the gate.
- Trust added: MSan, Clang's pass, its interceptors, an -O1 object; the
  static check, the tool, its library rows and Clang's AST.
- Cost: MSan about 150 lines and no new tool; the static check 300 to 600
  lines and a new tool (inferred both).

Both are on source or an unshipped object, not the shipped -O2 one.

## What would still not be proved

The table's own completeness (`rows naming no opcode` stays above 0); that a
request means what dcfs does with it; values of the named fields (a finite
`ValueCase` list); the compiler; the kernel; the shipped object; for the
static check, its library rows.

## Appendix: sources and the experiment

Read 2026-12-23 and 24 through a page summariser (wording its paraphrase):
github.com/klee/klee/releases (3.3: 2026-10-15, LLVM 17 to 19 full, 18
recommended; libc++ since 2.0, exceptions since 2.2), klee-se.org/docs
(solver time-out and cut-path reporting not found), github.com/diffblue/cbmc
(6.11.0, 4-clause BSD, "C and C++", changelog C++ fixes only at 6.0.0),
github.com/esbmc/esbmc and /releases (v8.9 16 Dec, Apache-2.0, C++ operational
models, Clang 18 or 22 unclear), crux-llvm README at
github.com/GaloisInc/crucible (LLVM 3.6 to 23, C++ with libc++ bitcode,
`--iteration-bound`, `--timeout`, BSD-3, Yices GPLv3 as subprocess),
github.com/GaloisInc/saw-script/releases (v1.6 2026-09-17; v1.0 LLVM up to
16), github.com/seahorn/seahorn, github.com/smackers/smack,
github.com/AliveToolkit/alive2 (MIT), github.com/angr/angr (BSD-2),
github.com/binsec/binsec (LGPL-2.1), github.com/cea-sec/miasm (GPL-2.0),
github.com/dafny-lang/dafny/releases (4.11.0), github.com/leanprover/lean4/
releases (v4.37.1, 2026-12-17), BCR `modules/z3/metadata.json` (4.15.2,
5.3.1). Not found: KLEE's licence, release years on several pages. Frama-C,
VST, RefinedC: unread, C only by my knowledge. Ours: `dcfs/fuse_wire.cc`,
lane 116's `decoder_check_test.cc` and engine files, the 2026-12-21 note
(2.4, EverParse appendix, "What consumes the table"), `decisions.md`.

Experiment: run 1 built the test (178 s remote, 215 actions, 94 remote cache
hits) and failed two cases of mine (a wrapped `n - 1` for the empty name;
the select). Run 2 passed. Run 3 planted the break and failed. Target
`//tools/fuse_extract:decoder_taint_test`, `--config=msan --config=remote`
through `bazel_gate.py`. KLEE and crux-llvm were not tried.
