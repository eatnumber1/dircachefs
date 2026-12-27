Written by: Sonnet 5.5 (2026-12-24), a worker for Product

# KLEE 3.3 on LLVM 22.1.8: what a port takes

Asked by russ, 2026-12-24. Marks: [m] measured (a Bazel run in lane 117,
branch `klee-llvm22`, remote); [r URL] read, 2026-12-24; [i] inferred.
The code is not on main: the tag `archive/klee-llvm22` keeps it (russ,
2026-12-26: "I want that work archived in case we want to bring it back some
day").

## Answer

KLEE 3.3 ports to our LLVM 22.1.8 with a patch of 14 added and 14 removed
lines in seven files, and it then runs our decoder: GETATTR (512 paths),
LOOKUP with names to 8 bytes, BATCH_FORGET (8 paths), and both of lane
113's planted breaks are caught [m]. What took the work was not the port but
the build around it (Z3 by CMake, runtime bitcode, libc++ as bitcode, stubs,
all by hand) and what KLEE does not tell you: it ends a path it cannot
execute with an error file and exit code 0, and by default it calls what it
does not know natively with symbolic arguments made concrete [m]. A green
KLEE result is only worth anything behind a closed list and a run check
(section 3), which I built in part (290 lines of C++). I am sure of the
port and of the three request shapes; I am not sure of the rest: KLEE's own
test suite was not run, no run was timed, and longer names and all opcodes
in one run were not tried. My advice is not to carry it as a second engine
now: on the shapes both tools did, KLEE proves nothing crux-llvm does not,
and crux reads LLVM 22 bitcode as it is. Carry it only if russ wants an
independent second implementation to cross-check crux; then budget 3 to 5
days to make its result trustworthy and 1 to 2 days at each LLVM move.

## 1. History of the project's LLVM steps (all [r], gh api, 2026-12-24)

All merged by Cadar; github.com/klee/klee/pull/N.
- 15, 16: PR 1664 (Nowack), 2023-10-27 to 2024-02-08, 136 files +1222 -614,
  26 commits.
- 17 to 19 build: 1745 (Rexodia), 2024-09-24 to 2024-10-25, 8 files +42 -12.
- 17 pass manager: 1814 (Cadar), 2026-06-30 to 2026-07-06, 4 files +264 -6.
- 19 tests and CI: 1827 (Cadar), 2026-09-26 to 2026-10-01, 12 files +105
  -46, 20 commits.

 PR 1664 is mostly tests (44 of its files are
test/Feature, 24 test/CXX, 20 test/regression); its library part is
lib/Module 11 files +518 -367, lib/Core 4 files +134 -32: opaque pointers,
removed passes, the old pass manager moved into "legacy" functions,
`aligned_alloc`, `get_rounding`. Two outsiders' "LLVM 18 support" PRs (1748,
1749, +18 lines, 6 files) were closed unmerged, as was 1648 ("[LLVM15]
remove deleted passes"). Intrinsics came later: `load.relative` 1806,
`ptrmask` 1803, unsupported intrinsics as external calls 1810, `abs` 1816
(all June to August 2026). Left open: 1834 (UBSan for LLVM 19 bitfield
conversions), issues 1853 and 1854 (an `__int128` crash and an unsound
overshift check, both 2026-12-16). Elapsed, from our LLVM release dates
[i]: 15 and 16 took 11 to 17 months; 17 took 33 months to its new pass
manager; 19 took 24 months to its tests. Nothing for 20, 21 or 22: no PR,
issue or branch (title search in the project, 2026-12-24); no fork found by
search. Alive: 21 commits on master since the 3.3 tag (2026-10-15), none
for LLVM; 90 open issues; releases 3.1 2024-02, 3.2 2025-12, 3.3 2026-10;
Cadar merges nearly everything, an outsider's 31-day merge shows a port
would be taken [i], but their pace is two years behind LLVM [i].

## 2. The attempt (measured)

KLEE v3.3 (master has 21 commits more, none of them LLVM); against
`@llvm-project` 22.1.8 from Bazel; Z3 4.15.2; hand-written BUILD files
(tools/klee_port, 262 lines + 116 of Starlark).
- Libraries compile after 11 errors in 7 files: `DataLayout(Module*)`
  removed 3; `Module::getTargetTriple` now a `Triple` 3; removed members
  (`Intrinsic::getDeclaration`, `TargetLowering::ExpandInlineAsm`,
  `GlobalObject::getAlignment`) 3; `cl::getRegisteredOptions` a DenseMap 1;
  a config macro of mine 1. None came from debug records, constant
  expressions, the pass manager (3.3 has the new one), GEP flags, captures,
  opaque types or the C++ standard (`-std=c++17`). One link error (the X86
  asm parser). Patch: 28 changed lines, tools/klee_port/llvm22.patch.
  `ExpandInlineAsm` is gone, so inline asm is no longer raised: any asm the
  executor meets ends the path with an error (measured, `absl::Mutex`).
- Left out: kleaver (not needed), uClibc and the POSIX runtime (the decoder
  makes no libc call that matters; symbolic files are lost), zlib (no
  compressed output), STP, metaSMT, the C++ exception runtime (we build
  `-fno-exceptions`). Z3 needs its own CMake rule: the BCR module failed the
  `std::atomic` check, and the toolchain's libc++ include path reaches CMake
  only through `CMAKE_CXX_FLAGS_RELEASE` (Z3 overwrites `CMAKE_CXX_FLAGS`).
  GNU `patch` takes the hand-written diff; Bazel's own patcher refused it.
- Toy: `x == 5` with symbolic x: "ASSERTION FAIL", 2 tests, Z3 [m].
- Decoder, with lane 113's harnesses and stubs (415cc408e) over a shim that
  gives `crucible_assume/assert/havoc_memory` KLEE's meaning; the bitcode is
  built under a Bazel transition (`-O2 -fno-jump-tables -fno-vectorize`),
  libc++ built from the same 22.1.8 source, `ir_tool cut` keeps what main
  reaches: GETATTR n = 0..64: 512 paths, 572,108 instructions, no error;
  n = 56 with plant (a) a refusal at `dummy == 7`: "check failed", and plant
  (b) bit 40 lost when bit 41 is set: "check failed", clean without them;
  LOOKUP n = 0..41, 44, 48: 2, 5, 9 paths, no error (names to 8 bytes;
  crux needed three LLVM flags for this); the whole 0..48 in one run did not
  end in about 70 minutes (stopped; not diagnosed); BATCH_FORGET 0..88: 8
  paths, 359,466 instructions, no error. With the vectorizers on it was red:
  "unimplemented intrinsic llvm.vector.reduce.add.v2i64". No run was timed.
- Not done: KLEE's lit tests (no `lit` or FileCheck in the tree), SETATTR,
  SETXATTR, RENAME2, names past 8 bytes, a symbolic length, all opcodes in
  one run, `-g` (debug records), the `-Weverything` and coverage steps (an
  experiment, nothing to land). I stopped when more mending no longer
  changed the estimate: the compile count stayed at 11.

## 3. What a compiler does not tell (what makes green false)

LangRef and release-note history, counted from release/18 to release/22
[r github.com/llvm/llvm-project, llvm/docs/LangRef.rst and ReleaseNotes.md]:
new in 19: `trunc nuw/nsw`, `nuw/nusw` on GEP, `initializes(...)`,
`llvm.ucmp/scmp`; 20: `icmp samesign`, `captures(...)` (21 replaced
`nocapture`), `llvm.fake.use`, `llvm.experimental.memset.pattern`; 21:
`dead_on_return`, constant `mul` removed; 22: `ptrtoaddr`, no alignment
operand on `llvm.masked.*`, one-operand `llvm.lifetime.*`, switch cases no
longer operands, `llvm.protected.field`. KLEE's behaviour, each [m] unless
marked [r] (probes in tools/klee_port/probes):
- New instruction (`ptrtoaddr`): the path ends, "illegal instruction"
  (`.exec.err`), run exit 0. As a constant expression KLEE stops: "Unknown
  ConstantExpr type", nonzero exit. Loud, but only if a `.err` file is read.
  (`llvm_unreachable` behind it is undefined without asserts [r
  ExecutorUtil.cpp].)
- New intrinsic (`ucmp`, `masked.load`): with `--external-calls=none` the
  path ends, "unimplemented intrinsic". With the default (concrete) KLEE
  calls it natively and finishes without a word: a symbolic argument would
  be made concrete, a constraint nobody wrote [r Executor.cpp
  `callExternalFunction`]. This is the likeliest false green.
- Poison flags (`nuw nsw exact inbounds nneg disjoint samesign nusw`),
  `undef`, `poison`, `freeze`: KLEE gives the wrapped value (probe: an
  overflowing `add nuw` reaches "wrapped"), zero for undef and poison, the
  operand for freeze [r IntrinsicCleaner.cpp]; nothing is checked. In the
  GETATTR module: `nuw` 9,908, `inbounds` 9,665, `nsw` 2,179, `nneg` 700,
  `disjoint` 290, `exact` 154, `samesign` 143, `poison` 169, `freeze` 30,
  `undef` 19. A proof says nothing about a run that makes poison. New stack
  bytes are random, not symbolic [r Executor.cpp].
- Attributes (`initializes`, `captures`, `dead_on_return`, `range`,
  `nonnull`, `noundef`): KLEE reads only `byval`, `signext` and a few of its
  own [r grep Attribute]. They are what the compiler may assume, so ignoring
  them can only add false alarms. Operand bundles: none read; dropping the
  `"align"` of `llvm.assume` is safe, an unknown bundle that changes a call
  would not be seen.
- Debug records: not instructions, so KLEE never sees them [i]. Lifetime
  with one operand: runs [m]. Atomics and `freeze`: lowered by KLEE's own
  passes (this is why 3.3's new pass manager matters).
- The harness itself: the stubs are models (digits of a number, `memchr`,
  the refusal's text, a lock that is always free, guards, vtables of
  libc++abi, `stdin`), and the 1 constructor dropped by `ir_tool cut`
  (`_GLOBAL__I_000100`, libc++'s) is a claim that no static initialiser
  matters. Exit code 0 with errors, and open soundness issues (1854), are
  KLEE's own.
- How one notices, built: `ir_tool gate` (212 + 77 lines) refuses every word
  of the module text and every intrinsic outside a closed list of 174
  observed words, sorted by what KLEE does with each; on GETATTR it refuses
  7 intrinsics, `asm`, `sideeffect`, `cold`: Abseil's `Mutex`, reached by
  the call graph, not by a run. Not built: operand-bundle tags, the
  signature of each listed intrinsic, a run check (any `.err` file, any
  warning not on a list, is red), the six probes as the canary at each LLVM
  move. `--external-calls=none` is a flag, free.

## 4. Runtime libraries

Intrinsic (7 files), Freestanding (5) and klee-libc (25) compile as bitcode
with our Clang 22 at `-O2 -std=gnu89`, unmodified, and `llvm-ar` joins them
[m]. Not tried: uClibc (a build of KLEE's fork), Fortify, the POSIX runtime,
the UBSan runtime (its LLVM 19 PR is open), klee-replay, KLEE's own libc++
build and exception runtime (we compile libc++ from llvm-project 22.1.8 as
lane 113 does) [m for the last].

## 5. Estimate

- It builds: done, 28 lines of patch and the BUILD files [m].
- It runs our parser: three shapes done [m]; SETATTR, SETXATTR, RENAME2,
  longer names and one run for all opcodes are left, about a day for each
  harness [i], and whether KLEE finishes them is unknown.
- Its results can be trusted: gate and probes begun [m]; the run check,
  bundle tags, intrinsic signatures and KLEE's own tests are left, 3 to 5
  days [i].
- Yearly, at each LLVM move: 1 to 2 days (11 errors over 3 releases, new
  words to classify, the probes to rerun) [i].

Size: a 94-line patch, a repository of about 900 lines of BUILD, Starlark
and C++, not a fork; Z3 and libc++ rebuild remotely (the first full build
took 7 minutes). Alternatives: Clang 19 beside ours for KLEE's input means a
second LLVM 19 for KLEE's libraries and bitcode of a compiler we do not
ship. Waiting for upstream means two years [i]. Downgrading 22 bitcode to
19 has no sound way: LLVM upgrades old bitcode, never downgrades, so it
would be the flag-stripping KLEE does anyway, done by a second LLVM.

## Appendix: commands and files

Everything under tools/klee_port (BUILD.bazel, klee_src.BUILD, libcxx.BUILD,
proof.bzl, ir_tool.cc, ir_lists.h, llvm22.patch, parser/, probes/). One
change outside: dcfs/BUILD.bazel visibility lines and one `exports_files`
(as lane 113 did), no source. Run `bazel build` with `--config=remote` and
`--remote_download_outputs=toplevel` on
`//tools/klee_port/parser:getattr_0_64_klee` (also `lookup_48_48_klee`,
`batch_0_88_klee`, `getattr_56_56_plant_a_klee`, `_b_klee`;
probes `//tools/klee_port/probes:ucmp_none` and the rest); the log is
bazel-bin/.../NAME.log. After a patch change:
`bazel fetch --force --repo=@klee_src`. The runs used `--max-time=300` as a
cap on the experiment; a run that reached it is not a verdict, none did
(LOOKUP 0..48 was run uncapped). Words refused by the gate on GETATTR: see
`getattr_0_64_cut_gate_report`. One slip: I ran `sed -i` once on
MODULE.bazel, reverted it at once.
