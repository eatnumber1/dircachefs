Written by: Sonnet 5.5 (2026-12-24), a worker for Product

# KLEE and crux-llvm on the decoder: what it takes, what it gave

Row F3074, second note (first: parser-proof-study-2026-12-23.md). Asked by
russ, 2026-12-24. Marks: (read) a source, URL and date 2026-12-24; (measured)
a Bazel run in lane 113, branch `parser-proof-third-party`; (inferred).

## Answer

Adopt crux-llvm for the decoder if the planned static check is not enough:
on our own code, with every byte of the message and its length symbolic, it
proves eight request shapes (GETATTR, LOOKUP, BATCH_FORGET, SETATTR,
COPY_FILE_RANGE narrow and wide, SETXATTR, RENAME2) accept and refuse as the
table's row says and decode every field to the bytes, in 1 to 50 seconds each;
names of any length (255 tried) and the four header refusals (`len`,
`total_extlen`, a request before INIT, a second INIT) in 1 to 2 seconds; and it
finds all planted breaks, among them a refusal at one odd value and one at a
name of exactly 200 bytes, which today's test (names to 8) misses (measured).
The cost is a prebuilt 35.7 MB binary, Z3, about 900 lines of ours (Starlark,
a bitcode rule, ten harnesses of 26 to 50 lines, a stub file of 130) and
stubs that only make a refusal's text, bar three libc contracts (below); it
runs on bitcode of our code at -O2, not the shipped object, has no Linux arm64
binary, and its memory model has open unsoundness reports (read). It proves
what the static check does not: that the decoded values equal the bytes for
every value, and that each accept and refuse is the table's. It does not prove
the opcode switch whole with expectations, the table, or the shipped object.
Taking the expectation from the table's row (`decoder_reference`) works for
GETATTR and LOOKUP, with the row's shape written out by hand (three lines);
not yet for SETXATTR. KLEE was not run: 3.3 takes LLVM 17 to 19 and ours is
22 (lane 117 measures a port).

## What ran (measured)

Fetch: `http_archive` of the crux-llvm 0.12 Ubuntu 24.04 tarball and the Z3
4.15.2 glibc 2.39 zip, each with its integrity hash. Bitcode: our Clang
22.1.8, `-O2`, `-fno-jump-tables`, three `-mllvm` flags that stop SimplifyCFG
speculating (`-phi-node-folding-threshold=0`,
`-two-entry-phi-node-folding-threshold=0`, `-speculate-one-expensive-inst=0`),
libc++ built from `@llvm-raw` source, `llvm-link`, the stubs linked over with
`--override`, `llvm-extract` from `main`. crux flags: `-x`, `--path-sat`,
`--path-strategy=split-dfs`, `--lax-pointers`. One run per request shape,
length symbolic, bytes symbolic, `len` assumed the length.

- Valid, with the loop `memchr`: GETATTR 0..64: 4 paths, 22 goals, 0.8 s.
  BATCH_FORGET 0..88: 6 paths, 1.6 s. SETATTR 0..130: 4 paths, 1.1 s.
  COPY_FILE_RANGE narrow and `_64` 0..100: 3 paths, 0.9 s each. LOOKUP 0..48
  (names to 7): 25 paths, 3.8 s. SETXATTR 0..56: 27 paths, 6 s. RENAME2 0..64
  (names of 8): 96 paths, 14554 goals, 49 s. With that loop a name of 32 bytes
  did not finish in 200 s: paths grow with the name.
- Valid, with `memchr` as a contract (two paths whatever the length): LOOKUP
  0..295 (names to 255): 5 paths, 44 goals; SETXATTR 0..303: 6 paths, 76 goals;
  RENAME2 0..566 (two names of 255): 8 paths, 189 goals; each about 1 s. The
  planted refusal at a name of exactly 200 bytes is found in all three, and not
  by the same runs with names to 8 (measured). So the bound on names is gone,
  on the one trust that libc's `memchr` returns the first byte it is asked
  for.
- Header: a whole GETATTR (56 bytes) and a whole INIT (104), `len`,
  `total_extlen`, the state and all bytes symbolic: Valid, 5 paths, 15 and 18
  goals, 1 s each.
- Every opcode at once, opcode and bytes symbolic, no expectation (memory
  safety and an answer): n 40: 42 paths; 56: 319; 100: 4875 paths, 15620 goals,
  133 s: grows about 15 times for 44 bytes.
- Expectation from the table's row, by `decoder_reference`'s `PlaceInRow`:
  GETATTR 0..64: Valid, 4 paths, 22 goals; LOOKUP 0..48 (contract): Valid, 4
  paths, 39 goals; GETATTR with the refusal at `dummy == 7` planted: found.
  Not ParseRowShape (it loads uninitialised padding of a `RowItem`: crux
  refuses), so the shape is written out: `push_back` of 1 to 3 items. SETXATTR:
  a report of a pointer difference "from different allocations" inside a
  vector's growth (libc++, 3 items): not solved. Left per opcode: the struct
  fields to the request's fields, 3 to 6 lines (GETATTR 6, LOOKUP 3).
- Plants: refusal at `dummy == 7`; bit 40 lost when bit 41 set; SETATTR `mtime`
  read from `MTIME_NOW`; the narrow clamp one too high (wide copy stays
  Valid); a refusal at a name of 200 bytes: all found at the assertion naming
  the check. Today's test, tried on the first two, misses the first.
- Same runs again, cache off: the same paths and goals, 3 of 3. `--timeout` and
  `--goal-timeout` set to 1,000,000 s: the same Valid. A run ends only by Valid
  or by the outer `timeout -s KILL`; "Unknown (incomplete)" is crux's give-up
  line, so green needs "Valid". Z3's seed: not read; the repeats agree.

## Trusted, and why none hides a wrong accept or refuse

In `tools/parser_proof/stubs.cc`, linked over the bitcode only.
`FastIntToBuffer` (4 overloads) writes one digit, `StrCat` of 2 to 4 arguments
and `CatPieces` return an empty string: they build the text of a refusal,
which nothing reads. `ProducedErrnoToStatus` returns an error `Status` with no
text: the real one wraps `ErrnoToStatus` of EIO, never OK (read,
dcfs/status.cc), so a refusal stays a refusal; it is called on refusals only.
Three are libc: `memchr`, as a contract (found at some k below n with the byte
there, or not found; the answer given once and kept for the same arguments, so
the decoder and the harness are told the same; it trusts that libc returns the
first match) or as the loop; `memmove` and `memcpy` of a length that is a
value, as a forward byte loop, so that a copy of no bytes from null is nothing
(libc++'s empty vector; right while the destination lies not inside the
source, as for a move to a new block). Also trusted: dropping the `"align"`
bundles (weakens), `--lax-pointers` and `--path-sat` (crux's), `llvm-extract`
(a lost initialiser shows as a load error, never as a pass), libc++ from
source, not the shipped binary.


## All served opcodes: the estimate

41 served opcodes, about 25 request shapes, so 25 runs of 1 to 6 s, the
two-name ones up to a minute: about 3 minutes CPU on 3 cores, 1 to 2 of wall
time, plus one bitcode compile after a change of `fuse_wire.cc` (about a
minute, cached otherwise) (inferred from the measured shapes). Harness: 26 to
50 lines a shape by hand, about 1000; with the row read by `PlaceInRow` about
3 to 6 lines of fields a shape and a 40-line driver, if the row-reading runs
for the other shapes as it did for two (not measured).

## Not done

KLEE, any run. crux-llvm: the whole switch with a symbolic opcode against
expectations, SETXATTR through `decoder_reference`, arm64, memory figures (no
`time` on the executor).

## Appendix

### KLEE and crux-llvm side by side

K = KLEE 3.3, C = crux-llvm 0.12. Cells say how known.
- LLVM. K: 17-19 (read). C: our 22 bitcode, bundles dropped (measured).
- C++ library. K: `--libcxx` (read), not run. C: libc++ 3.6.2 and 7.1.0
  bitcode shipped (measured); ours as bitcode works (measured).
- Exceptions, RTTI. K: exceptions since 2.2 (read). C: not covered (read);
  ours is `-fno-exceptions`, no RTTI use reached (measured).
- Templates, variant, StatusOr, span, string_view: C: all ran (measured);
  `variant` needs `split-dfs` (merging cannot resolve its dispatch).
  `std::string`: at -O0 its bitfield load fails; at -O2 fine (measured).
  K: not run.
- Unknown external call. C: a goal failure naming it, so a model is needed:
  `memchr`, `__errno_location`, `strerror_r` (measured). K: runs it natively
  (inferred).
- Symbolic length, bytes: C: yes (measured). Symbolic allocation size: not
  covered (read).
- Loops without a bound: C: `-i N`; at 64 an internal assertion (measured);
  none needed with the concrete bounds of our loops.
- Memory errors: C: reported as "Error during memory load" etc (measured).
- Assertions, assumptions: C: `crucible_assert`, `crucible_assume`
  (measured). Overrides: stubs in bitcode (measured), no API (read).
- Counterexample: C: the failing assertion's line (measured); an executable
  did not build in the sandbox (no `stdint.h`, measured).
- Solvers: C: Z3 used (measured); yices, cvc5, bitwuzla, boolector (read).
- Give-up: C: "Unknown (incomplete)" and paths left (measured).
- Soundness: C: green means every path ended and every goal proved
  ("Total", "Proved" equal, measured); its authors' open reports: `memcmp`
  with symbolic bytes #1945, a load after `memset` #1923, a load after a
  `memcpy` in a branch #1935 (read, 2026-12-24). K: `__int128` overshift
  #1854 (read).
- Upkeep: C: 0.12 of 2026-01-29, 0.13 "Support LLVM 22" unreleased, 71 open
  issues naming C++ (read). K: 3.3 of 2026-10-15, two branches, 34 open
  issues naming C++ (read), LLVM support lags LLVM by about two years (read).

### The first fifteen runs, and sources

Blockers met, in order, and what removed each (all measured). 1: crux 0.12's
bitcode reader rejects operand bundles (the `"align"` on `llvm.assume` of
libc++'s allocator): removed with `sed` over the text IR. 2: the whole module
(358k lines at -O0) did not finish in 7 minutes: `llvm-extract` with
`--recursive`, `--keep-const-init` and `--func=main`, `--rfunc` of the
variant dispatchers and `--ralias` of the `StatusBuilder::Rep` and string
constructors and destructors (extract drops the aliases of C1 and D1). 3: a
symbolic length made `StrCat` format a symbolic number: an internal
assertion (What4, Builder.hs:4724) or a time-out: the digit and `StrCat`
stubs. 4: at -O0 a bitfield load in `basic_string::__long` fails, at -O2 a
relative lookup table is rejected: `-O2 -fno-jump-tables`. 5: the refusal
calls `ErrnoToStatus`, `strerror_r`, `__errno_location`: the
`ProducedErrnoToStatus` stub. 6: a symbolic index into the variant's dispatch
table: `split-dfs`; the opcode switch forked 45 ways: `--path-sat`. 7: the
pointer `memchr` returns is subtracted from the base before the null test, a
select at -O1 and -O2: the three `-mllvm` flags (at -O1 and plain -O2 it
failed: "Invalid pointer operation: Sub"). Without a model `memchr` is
unresolved: the loop stub. Sources: github.com/GaloisInc/crucible releases
and crux-llvm README, CHANGELOG (0.13 "Support LLVM 22"), issues; z3 release
page; github.com/klee/klee releases, PRs 1664, 1745, 1814, 1827, issues,
branches; packages.debian.org (no `klee` package; `fonts-klee` only). All read
2026-12-24 through a page summariser. A prebuilt KLEE of known origin: none
found (Debian has no package; the 3.3 release shows two assets, not listed).
