# Mutation testing (steps 26.5, 26.5d, 12.13)

Limited mutation testing of the protocol code: a mutant that no test kills is
a missing test. It is a tool, not a test or a gate: running it takes hours and
starts Bazel itself. (Its own tests are host tests: `//tools/mutation/...`.)

An exception to "everything goes through Bazel", on purpose: the tool drives
Bazel, so `generate` runs the pinned clang on the file's own compile command
(from `bazel aquery`) outside the action graph for the AST dump. Its unit tests
run the same pinned clang as a Bazel data dependency.

## What is mutated

`scope.txt` names the files and, per file, the functions:
`dcfs/metadata_cache.cc` and `dcfs/backing.cc` (every function), the
protocol paths of `dcfs/dir_cache_fs*.cc` (every function that calls a
`Begin*`/`End*`/`Mark*` function, plus the named Forget, ForgetRemoved,
Release, the sync and reconcile helpers) and `dcfs/fuse_dispatch.cc` (the
request handlers with frames of their own). The sites come from clang's own AST
(`-ast-dump=json`,
the pinned clang 23, the file's compile command from `bazel aquery`), so macros
and templates are not guessed at by a regex; a node of a header taken for one
of the main file is dropped (`sane()`).

## Operators

Each is a function in `cpp_operators.cc`, with a unit test in
`cpp_mutants_test.cc` on the
committed C++ fixture `fixture.cc`. The test compiles the fixture with the
pinned clang (a Bazel data dependency) through `AstDumpArguments`, the
function production uses on `dcfs/`, so the AST under test is clang's own and
nothing but the source is checked in (the dump takes 0.3 s; the fixture
includes no header, its `absl` and logging pieces are stubs with the real
names). The report's unit is the operator's name:

| operator | what it does |
|---|---|
| `relational` | `<` <-> `<=`, `>` <-> `>=`, `==` <-> `!=` (the operator token of a builtin binary operator) |
| `logical` | `&&` <-> `||` |
| `negate` | the condition `X` of an if, while, for or `?:` becomes `!(X)` (`negate-if`, ...) |
| `enum-swap` | `kFound`/`kNegative` and `kPresent`/`kAbsent` exchanged (the tri-state records) |
| `constant` | an integer literal in a comparison or in `+ - * / %` (and `+=`...) becomes N+1, N-1 or 0 |
| `delete-statement` | an expression statement (a call, an assignment, `++`/`--`) or a void call anywhere becomes `(void)0` (`delete-call End`, `delete-statement`); a `Begin*`/`End*`/`Mark*` call returning `absl::Status` and used as a value becomes `absl::OkStatus()` |
| `status-return` | in a function returning `absl::Status`: `return <error>` becomes OK and `return OkStatus()` an error; in one returning `absl::StatusOr<T>`: a returned value becomes an error (an error has no OK value to make up; returns inside lambdas are not the function's) |
| `swap-args` | two adjacent arguments of one call, of the same type and different text, exchanged |
| `drop-branch` | not in the default set (`generate --operators=drop-branch`): the condition `X` of an `if` or `?:` is made to never hold, `(X) && false` (`drop-branch never if`), or to always hold, `(X) \|\| true` (`drop-branch always if`; `?:` likewise). See "Drop-branch" |

## Drop-branch

russ, 2026-12-25: "I prefer it stay if it's a no-op. I want to minimize the
number of branches in our code, so if something is a no-op it should stay."
A branch is needless when it can be taken out and nothing notices.
`negate` flips a condition, which nearly always breaks something; it does not
find a special case beside a general path that does the same. `drop-branch`
makes the condition constant instead, so that only one arm can run: if every
test still passes, that arm, or the condition, is a candidate to delete.

- X is still evaluated (`(X) && false`, not `false`): a call in X keeps its
  effects, so the mutant changes the branch and nothing else, and a variable
  only X reads stays used (the -Weverything build would refuse it).
- With an `else` both mutants are made, each leaves one arm. Loops
  (`while`, `for`, `do`) have none.
- `if (T x = E)` becomes `if (T x = E; (x) && false)`: the declaration and its
  initializer stay. An `if` with an initializer (`if (init; X)`) changes X only.
- No mutant is made, and `generate` prints a count with the reason, for: an
  `if constexpr`, a constant condition (`if (true)`), a declaration together
  with an initializer in one `if`, a declaration that is not one variable, and
  a condition not spelled in the file (a macro's).
- The macros of ours that hide an `if` (`RETURN_IF_ERROR`, `ASSIGN_OR_RETURN`,
  `RET_CHECK`) are not touched: their `if` is spelled in a header, and the error
  arm is `status-return`'s subject. Arid places stay arid (`LOG`...).
- A mutant is `(X) && false` as `before`/`after` for `equivalent.txt`, the
  usual key. When the file is written (`WithMutants`), its
  first line is a pragma that ignores `-Wunreachable-code-aggressive`,
  followed by `#line 1`: clang reports the dead code of a constant
  condition as an error under our -Weverything, also code before the
  condition (the `++i` of a loop whose body now always returns), and a
  pragma inside a macro's argument is not supported.
- It is not in the nightly's set: it doubles the mutants of every `if`.
  `generate --operators=drop-branch` (any operators, with commas) asks for it.

### Who notices

For a killed mutant of `drop-branch`, `run` sorts the killers by kind, from
Bazel's build graph (`tools/bazel query --output=graph`, `test_graph.h`),
not from names. The daemon is a `cc_binary` of `dcfs/main.cc`. A test is
`inside` when it reaches the mutated file's library without passing a daemon
(its own binary links it: `dir_cache_fs_test`), `outside` when it reaches it
only through one (the finished daemon is data of its guest's image). The
report ends with three lists: nobody notices (the survivors), only inside
tests notice (with how many: a `--keep_going` run of the inside tests after
the first kill), and outside tests notice (with the test).

What the usual killers cover: `--config=fast //dcfs/...` and the trace test run
only inside tests (110 small tests of `//dcfs`, each a guest or a host
binary; none runs the daemon but `warning_flags_link_test`). The tests of the
finished daemon are in `//test/...` (207 small, 91 medium, 2 large and 45
enormous on 2026-12-25), none of them among the killers. `--outside_tests`
runs the small ones first, in one Bazel invocation, and so is the cost of
knowing: a mutant that no outside test kills has run all of them. The run on
the unmutated tree has them too, since one that fails there would kill every
mutant. (Two of the counted small ones, `expected_skips_fixture_test` and its
UML twin, are incompatible with every platform and skipped.) Without the flag
the first list holds mutants outside tests might still notice, and the report
says so.

### The backfill

`.github/workflows/mutation-drop-branch-backfill.yml` (started by hand: Actions,
"Mutation drop-branch backfill", Run workflow; nothing schedules it) makes every
`drop-branch` mutant of every shipped file of `dcfs/` once. Inputs: `files`, a
path prefix (empty: all; start with one file, `dcfs/time_convert.cc`, to see
the run work), `outside_tests` (default off: the small tests of the finished
daemon run first; their cost is unmeasured, and a small run measures it) and
`count_killers` (default off: slow).

The files come from the build graph (`scope_graph.h`, `generate --from_graph`):
a `.cc` or `.h` that a `cc_library` or `cc_binary` that is not `testonly` owns.
A test file is out. A header is dumped with the compile command of a source
that includes it (`scope_graph.h`): first the sources of its own library, then
those of every other shipped rule, in rule-name order, the first that includes
it directly or through headers; that rule's own command, with its own include
path, is the one used. A header with no branch is "0 mutants", not a gap. A
file no rule owns, a header no shipped source includes, a file clang
refuses, and a header whose text has an `if (` while its dump holds no function
of it (an `#include` in an inactive `#if`) are named under "Files not mutated"
in the job summary, never left out in silence. A failed build, a failed
download or a missing compile action is not named: it ends `generate`, and the
plan job is red. The branches left out inside the files that were mutated are
counted by reason (arid function, arid span, a condition not spelled in the
file, `if constexpr`) in `plan/skipped.json` and printed by `report` as "N
branches not mutated". On 2026-12-25 `generate` found 68 files with 3,752
mutants; two headers were named, `bedrock/concat.h` and `dcfs/log_open_flags.h`,
which only tests include. The branches left out inside the mutated files
were 2,399 conditions not spelled in the file (macros), 11 `if constexpr`, 38
in arid spans (36 log or `DCHECK`, 2 error-builder messages) and 10 in arid
functions (diagnostic strings): 2,458 in all.

The `plan` job makes the list once; `mutate` runs it in shards of 25 mutants
(`max-parallel: 10`: GitHub gives 20 jobs at once, the rest is the ordinary
CI's), each uploading its result and manifest; `report` merges them
(`mutate report --shards_dir`) into the summary and the artifact
`backfill-result`, and is red when a shard is missing, was cut, or a mutant
ended in a tooling error.

Reading the summary, under "Who notices":

- **nobody notices**: the tests that ran let the branch through. Its heading
  says which ran. Delete the branch, or write the test that notices.
- **only tests that link the library notice**: a unit test sees it and no
  test of the finished daemon was asked (without `outside_tests` that is all
  of them). With `count_killers`, how many tests.
- **tests of the finished daemon notice**: an end-to-end test sees it, with
  the first one that did.

### Reach: the tests that can notice first

A mutant's build is cheap; the cost is the tests: one that nothing kills runs
every guest (about 2,850 test-seconds). A mutant that makes a condition always
false can be noticed only by a test in which the condition was true at least
once, one that makes it always true only by a test in which it was false. So:

1. One `bazel coverage` run of the small tests that run a daemon and the usual
   killers, with `--build_event_json_file=BEP`; then `mutate reach` with
   `--testlogs` (the run's testlogs directory), `--bep` and
   `--out`. Only the tests the run's event file names are read (an output
   base keeps the `coverage.dat` of tests the last run did not run, with other
   line numbers); the labels are the only thing read of the file, which holds
   the command line. A test with no usable file (sharded, skipped, a file with
   a line past the end of its file in the tree, or none of `dcfs/` that ran)
   is `unknown`: never in phase A, always in B. A UML twin takes the lines of
   its QEMU target. A line's conditions are a union: a test is never left out
   wrongly.

2. `run --reach reach.json` (implies `--outside_tests`; `--batch N`, default
   20). Phase A, per mutant: the outside tests that saw the needed side, then
   the usual killers that did. A kill is a kill. What A does not kill, and
   what only a test linking the library killed while some outside tests have
   not run, goes to phase B: batches of mutants in one tree (no two of one
   condition or of overlapping text), the outside tests once with
   `--keep_going`, then, for the survivors, the usual killers. After a batch
   that passes, each of its mutants runs alone, because one can hide another
   in the same tree (an early return that is always taken): only a mutant that
   passes alone has "survived". A red batch is split in two until each red has
   its mutant; a batch that does not build is split the same way. A is only an
   order: what it misses costs time and never a verdict.

## Arid nodes

`arid.txt` lists, with a reason per rule, where a mutant is noise and none is
generated (`cpp_arid.h` documents the rule kinds): `LOG`/`VLOG`/`PLOG`/`DLOG`/
`LOG_IF`... statements and `DCHECK*` (a text scan finds the statement), the
message streamed after a `CHECK(cond)` (the condition itself is mutated: it
aborts), functions named `AbslStringify`, `ToString` or `DebugString`, testonly
hooks (`...ForTesting`, `TestOnly...`), and the message streamed into an error
builder (`NotFoundErrorBuilder() << "..." << x`: an AST rule on the head of a
`<<` chain). A test (`cpp_arid_test.cc`) shows that a mutant in a
log stream is not generated and that every rule has a reason.

## Sampling

`generate` keeps the cost flat as operators are added:

- at most **one mutant per source line** and at most `--per_function N`
  (default 2) per function, the operators taking turns inside a function so a
  cut keeps each represented;
- the choice is the order of a hash of `--seed` (default 1; printed; the
  scheduled job no longer passes one: see "The rotation") and the mutant's
  stable id, so a mutant keeps its place when code elsewhere
  changes;
- `--all` writes every candidate (to look at them, or to find equivalents).

`run --sample N --seed S` (development) takes N of the mutants, operators
taking turns. Nothing scheduled samples any more: the nightly mode has no
budget and the rotation has no choice at all. These options remain for a
hand run (`generate` without `--group`, `changed` with a small
`--max_mutants`, `run --sample`, `--time_budget`), which is why they were
kept when the weekly sample went.

## Equivalent mutants

`equivalent.txt` lists mutants no test can kill, one JSON object per line,
keyed by a stable id: `file`, `function`, `op`, `before`, `after` (text, not
line numbers; whitespace-insensitive; `after` is empty for a deletion, as
TLA's `drop-step`) and optionally `nth` (the n-th identical mutant of the
function, in source order), with a `reason` that
the tool insists on. `run` and `changed` do not run a listed mutant:
its result is `suppressed` (with the reason) and the summary counts it apart.
Today it holds the 11 `End()` deletions on a path that returns at once after
a refused interruption point (`if (interrupted) { mutation.End(); return
interrupted; }`): the destructor ends the mutation at the return and nothing
runs between the two. (The `End()` before phase-3 refreshes is not
equivalent: see the `...ReadsItsAttributesInFlightThenEnds` tests.) It
holds 18 more of `dcfs/`, left by the 2026-12-23 nightly run, each planted
by hand and each with the reason nothing can differ: symmetric arguments
(BtimesAgree, std::max, set_union), a `reserve`, a guard that cannot fail
or a branch that cannot be reached, an `End()` the destructor repeats. Not
there, though alive: the `BackingCall` hooks (they change the fault sweeps'
list of sites), trace events that nothing consumes for a file, and mutants
that change a log line or a column no read sees: they are not equivalent,
only harmless. It also
holds the equivalents of `formal/dcfs.tla` that the P6-S1 and P6-S7 runs
found, each with its reason. To add one: copy the `SURVIVOR` line's
function and text, find `nth` with `generate --all` (always give it: an
entry without `nth` suppresses every identical mutant, also ones added
later), and write the reason. `nth` counts
in source order, so editing the function can re-target an entry: `generate`
warns about every entry that matches no mutant (its code went: delete or
re-key it) or several (add `nth`), so re-key from `generate --all` when it
does. Equivalents are split off before sampling, so they take no line or
function slot from live mutants.

## Running it

```
tools/bazel run //tools/mutation:mutate -- generate --out /tmp/mutants.json
tools/bazel run //tools/mutation:mutate -- run --mutants /tmp/mutants.json \
    --result /tmp/result.json [--sample 25 --seed 1] [--only 3,7,12]
tools/bazel run //tools/mutation:mutate -- report /tmp/result.json
```

Every Bazel the tool runs (the `info`, `aquery` and `build` of `generate`, and
the tests and the `clean --expunge` of `run`) is the program `--bazel`: the real
workspace's `tools/bazel` unless told otherwise, never the scratch copy's, which
a mutant may change.

`generate` takes about two minutes (three AST dumps of 150, 60 and 110 MB).
`run` copies the tree (`git ls-files`, plus `user.bazelrc`) to a scratch
directory with its own Bazel output base inside it (`--output_base`); the
baseline and every mutant use the disk cache `.bazelrc` sets, the same
flags on every call (Bazel runs every action again when `--disk_cache`
changes between builds), so only the mutated file's compile, the links and
the tests are redone. The output base is `tools/bazel clean --expunge`d and the
scratch directory removed when `run` ends, also on an error or SIGTERM (which
becomes an exit); only `kill -9` leaves them behind (`/tmp/dcfs-mutate.*`).
It first runs the killers on the unmutated tree (the baseline: a failing tree
is a tooling error, and the cold build is paid there, not by the first mutant).
For each mutant it edits the file, runs

```
tools/bazel test --notest_keep_going --test_output=errors --build_tests_only --config=fast //dcfs/...
tools/bazel test --notest_keep_going --test_output=errors //dcfs:dir_cache_fs_trace_test
```

(two phases, the second only for a mutant the first did not kill: a size
filter such as `--config=fast` applies to every target of an invocation and
would drop the medium trace test; `--killers "phase;phase"` replaces them) and
restores the file. Each run has `--//formal:trace_guest_in_test` too: a trace
test records its guest in a build action otherwise, and a guest that fails on
the mutant is then a failed build, which is an `error`, and not a kill. Exit
status 3 (a test failed or timed out) is `killed`, but
the killing target is rerun with `--nocache_test_results` and a pass makes it
`flaky` (listed as `FLAKY`, not a kill); 0 is `survived`; 1 is `invalid` (the
mutant does not compile; not counted) only when the compiler's error is in the
mutated file, otherwise `error`, a tooling failure (exit 2). An invocation that
runs over `--timeout` is an `error` too: Bazel names a test that hangs, so what
is left is slow tests, which say nothing of the mutant.
`--build_tests_only` keeps a size filter to what it selects: Bazel builds every
target of the pattern otherwise, and TLC checks a model in a build action.
`--notest_keep_going` ends the mutant at its first failing test, so killed
mutants are cheap and survivors cost the whole tier. The result file is
rewritten after every mutant, so a long run can be read while it goes.

## Reporting

`run` prints a table, per operator, of killed / survived / invalid /
suppressed / error and the mutants per hour (mutants that ran over the time
they took), then the survivors **grouped by function**:

```
== dcfs/dir_cache_fs.cc Release: 2 survivors
SURVIVOR dcfs/dir_cache_fs.cc:1738 in Release: relational: `<` -> `<=`
```

(the diff is the tokens that changed). `report RESULT.json...` merges result
files (the rotation's `report` job puts its output in the job summary, so
the next sweep can be judged against the last). `--survivors_out` and
`--summary_out` write them to files.

## In CI, and `changed` by hand (step 26.5b)

- **`changed`** is for local use: `mutate changed --range=BASE..TIP
  --max_mutants 0 --time_budget 0 [--shard K/N]` mutates
  the functions of `scope.txt` (`--lang tla`: of `tla_scope.txt`) whose lines
  the range touches (the `git diff -U0` hunks, mapped to the AST's function
  ranges), minus the suppressed ones, and runs every candidate:
  `--max_mutants 0` means no budget, no one-per-line sample and no seed
  (given a number, it is the seeded sample's first N and the surplus is
  reported as "not run"; `--time_budget` does the same for the wall clock).
  Every shard makes the same selection (source order) and runs the K-th of
  N shards, which tile it: contiguous id slices of C++, every N-th id of
  TLA+. A range that touches
  nothing in scope runs nothing. A base the checkout does not have means the
  tip against its parent (a new branch's all-zero base; the old tip of a
  force-push, on which `git diff` exits 128: CI run 39000396656, step 26.35).
  CI ran it on every push until 2026-12-21 and every night until 2026-12-24,
  when russ let it go ("Ok"): the rotation runs every mutant once a week, and
  a busy night's range held 1,526 of the 2,382.
- **The rotation** (`.github/workflows/mutation.yml`, every night and by
  `workflow_dispatch`): see the next section. It replaced the weekly sample.

## The rotation

russ, 2026-12-24, on the weekly run that sampled with the run number as its
seed: "Absolutely not; no random sampling. The tests must be deterministic.
... however if you want you can partition it into 7 groups that run on each
night in the week, so we get a full rotation by the end of the week."

`generate --group K/7` writes **every** candidate of a language, minus those
of `equivalent.txt` (which go along as `suppressed`), that belongs to group K.
The group is a hash of the mutant's stable key (`MutantKey`: file, function,
operator, before and after text; never a line, a position or a seed), so an
edit elsewhere moves no mutant to another night, and two mutants of one key
(`nth`) share a group. It refuses `--seed`, `--max_mutants`, `--per_function`,
`--all` and `--range`. On 2026-12-24 the real scopes (2,392 C++ candidates,
7,845 TLA+) split into groups of 311 to 370 C++ and 987 to 1,229 TLA+.

`mutation.yml` runs one group a night, both languages, the whole scope:

- the first job (`group`) computes K once: the UTC weekday (Monday 1 to
  Sunday 7) of the run's `created_at`, not of "now", so a run
  that starts hours late or is re-run keeps its day; a dispatch may name a
  group;
- one matrix with `lang` (5 C++ and 23 TLA+ shards), `max-parallel: 5` over
  both, each shard under four hours. The largest night is 6,347
  machine-minutes, 21.2 hours over 5 runners; the nights of the groups 2 to 4
  took at most 19.8 (the arithmetic is in the comment of `mutation.yml` and
  checked by `tools/ci_workflow/rotation.cc`). The kernel cache is linked in
  first, so a C++ baseline is not 35 to 56 minutes;
- the test that killed a mutant in the last run of its group runs first, alone
  (`run --group=K/7 --groups_dir=DIR`), and its kill ends the mutant. This
  order changes no verdict: a kill is confirmed as any other, and a mutant that
  this test does not kill again, for whatever reason, gets all the tests, which
  judge it as if it had not run. A mutant that several tests kill names the one
  of the last run, where the usual run names the first that failed;
- no time budget: the content of a run never depends on a clock. The
  350-minute limit only ends a hung or mis-sized shard. Each shard writes a
  manifest first (`run --manifest_out`), so the report names the mutants a cut
  or dead shard left undone, and the run is red;
- `mutate rotation` (the `report` job) merges the shards and compares with
  the latest earlier completed run of the same group, by stable key: first
  the new survivors (surviving now, not surviving or not present then), then
  the survivors gone, then the count of the standing ones (the full list is
  the artifact `mutation-group-K-survivors`). Its baseline is found by
  `workflow_steps earlier-groups`, which lists the unexpired artifacts
  `mutation-group-K` of this repository's runs on `main` (only a complete run
  uploads one, retained 90 days); when there is
  none (a first run, or the earlier one expired) the report says so and every
  survivor is new. Only a tooling error or an incomplete shard makes the run
  red, never a survivor;
- the run's summary ends with the C++ score over the latest result of each of
  the seven groups that exist (the other groups' `mutation-group-G` artifacts,
  and this run's if complete), and says how many groups it rests on
  (`Rests on N of 7 groups`).

**TLA+ survivors of the small tier are candidates, not gaps, and nothing
scheduled runs a model mutant against the medium tests any more.** The
rotation runs the small `//formal` tier only. The weekly `mutation-tla` it
replaced ran without `--tier`, so what survived the small tests met the
medium ones too; that run was a random sample, which russ has ruled out, and
the rotation is not a superset of it for the model. The reason is cost: on a
runner (2026-12-24) a survivor costs 8 machine-minutes in the small tier and
56 more in the medium one, which a night of about 1,121 mutants does not
fit. Of 20 TLA+ survivors drawn on 2026-12-24, 14 were killed by the medium
and large tests, so read a TLA+ survivor as a mutant to check against the
larger tiers before it is a missing test. Planned (row F2016, after the
rotation's first full week): judge the rotation's new model survivors by the
medium tier in a job after the report, in a fixed order and a fixed number a
night so that it fits, once a first full week says how many a week brings.

The nightly's TLA+ part (every changed definition, russ, 2026-12-21:
"Nightly, exhaustive") went by his word of 2026-12-24, asked how the nightly
should test the formal models and told that "nightly, exhaustive" does not
work after a busy day and that a real gap may take several nights to show up:
"Absolutely not; no random sampling. The tests must be deterministic. ...
however if you want you can partition it into 7 groups that run on each night
in the week, so we get a full rotation by the end of the week."

The shards must agree on what they cut: each runs `generate` itself, so each
manifest also carries the size and a sha256 digest of the whole group's list
before slicing (identities in order: language, key, `nth`, start, end).
`rotation` is red, and "Not compared", unless all shards of a language agree
on both and the union of their slices has that size with no mutant twice.

The tests cover the modes: sampling (one per line, the per-function
bound, seeds, the budget), the groups and the rotation report, equivalents,
the report, the hunk-to-function
mapping, the shards, the exit codes (survivor: 0 on the schedule and 1 per
push, tooling error: 2), and `run` end to end over a throwaway git repository
with a fake bazel.

## First sweep (2026-10-08, step 26.5d)

`generate` (seed 1, `--per_function 2`) gave 354 mutants (343 to run and 11
suppressed) from 1582 candidates over `dcfs/metadata_cache.cc`,
`dir_cache_fs.cc` and `backing.cc`. A full run would take about 30 hours at
this machine's load, so `run --sample 30 --seed 1` ran 30 of the live ones
(9%, the operators taking turns), after the baseline run (which passed). The
11 suppressed (equivalent) mutants are counted but not run:

| operator | killed | survived | invalid | suppressed | error | flaky | total |
|---|---:|---:|---:|---:|---:|---:|---:|
| constant | 3 | 0 | 0 | 0 | 0 | 1 | 4 |
| delete-statement | 2 | 2 | 0 | 11 | 0 | 0 | 15 |
| enum-swap | 2 | 1 | 0 | 0 | 0 | 0 | 3 |
| logical | 1 | 0 | 3 | 0 | 0 | 0 | 4 |
| negate | 3 | 1 | 0 | 0 | 0 | 0 | 4 |
| relational | 3 | 1 | 0 | 0 | 0 | 0 | 4 |
| status-return | 3 | 1 | 0 | 0 | 0 | 0 | 4 |
| swap-args | 1 | 2 | 0 | 0 | 0 | 0 | 3 |
| **all** | 18 | 8 | 3 | 11 | 0 | 1 | 41 |

30 mutants ran in 10003 s: **10.8 mutants per hour** (333 s each) under load
(load average 16; a kill is also rerun once to rule out a flaky test). The
8 survivors, the next 8.2x list (not fixed in this step), by function; one
mutant was `flaky` (`Tmpfile`, `dir_cache_fs_test` failed once and passed on a
rerun):

- `dcfs/backing.cc:1831` `FsyncDirFd`: error->ok `FsyncFd(*dir, datasync)` -> `absl::OkStatus()`
- `dcfs/backing.cc:672` `InitRoot`: negate-if `!inserted.ok() && !absl::IsAlreadyExists(inserted)` -> `!(!inserted.ok() && !absl::IsAlreadyExists(inserte`
- `dcfs/backing.cc:1974` `ProbeRecoveredRows`: delete-statement `gone = true` -> `(void)0`
- `dcfs/backing.cc:1999` `ProbeRecoveredRows`: relational > `>` -> `>=`
- `dcfs/backing.cc:1586` `RecordNewChild`: swap kAbsent/kPresent `Probe::Kind::kAbsent` -> `Probe::Kind::kPresent`
- `dcfs/backing.cc:510` `RefuseReservedIno`: swap-args `"Backing inode number ", stx.stx_ino` -> `stx.stx_ino, "Backing inode number "`
- `dcfs/backing.cc:1750` `UnlinkAt`: delete-call BackingCall `BackingCall(ctx, "unlinkat")` -> `(void)0`
- `dcfs/metadata_cache.cc:312` `WithStatx`: swap-args `stx.stx_rdev_major, stx.stx_rdev_minor` -> `stx.stx_rdev_minor, stx.stx_rdev_major`

The `BackingCall` deletion is a trace hook; others may be equivalent or arid
(triage them into `equivalent.txt` or `arid.txt`).

## TLA+ mode (step 12.13)

`mutate --lang=tla` mutates the TLA+ model (`formal/dcfs.tla` and the
modules of `tla_scope.txt`: the `dcfs_*` modules, `ident`, `lifetime`,
`reval` and the `Trace*` modules; not the `MC*` harnesses, whose mutants
would change a test, nor the
`known_bugs/` and `limitations/` variants) and asks which mutants no `//formal`
test tells from the real model. A survivor is an under-specified property:
the model, with that step changed, still passes every test, including that
every known-bug and limitation test still finds its counterexample (a mutant
that silences a known bug is killed by that test). It is one tool and one
report: the same `generate`, `run`, `changed` and `report`, the same sampling
(one mutant per line, `--per_function`, the seeded hash order), the same
`equivalent.txt` (an entry for a `.tla` file is matched only in this mode),
the same table and `SURVIVOR` lines.

```
tools/bazel run //tools/mutation:mutate -- generate --lang tla \
    --modules=formal/dcfs.tla --seed 1 --max_mutants 20 --out /tmp/tla.json
tools/bazel run //tools/mutation:mutate -- run --mutants /tmp/tla.json \
    --result /tmp/tla-result.json --tier small [--time_budget 90]
tools/bazel run //tools/mutation:mutate -- changed --lang tla --tier small \
    --range BASE..TIP --max_mutants 10 --result /tmp/tla-changed.json
```

`generate --lang tla` needs neither Bazel nor clang (about half a second for
`dcfs.tla`: 1,350 candidates). `run` takes the language from the mutants file.
`--max_mutants N` keeps N of the sample (seeded, operators in turn);
`--time_budget MIN` stops `run` from starting a mutant after MIN minutes (the
remaining ones are "not run"); `--modules=PATH,...` replaces the scope
file. `run` copies the tree as before, writes the mutated module into the
copy and runs, with one Bazel invocation per phase,

```
tools/bazel test --notest_keep_going --test_output=errors --build_tests_only --config=fast //formal/...
tools/bazel test --notest_keep_going --test_output=errors --build_tests_only --test_size_filters=small,medium //formal/...
```

(the small tier, then the small and medium tiers: the small results are
cached, so the second phase costs only the medium tests; `--tier small` stops
after the first, as the nightly job does; a medium `MC_nolock_small` joins the
second phase when 12.12a adds it, with no change here). The `//formal/...`
targets include the TLC tests and the trace validation of hand-written logs;
the guest traces (`tla_trace_test` in `//dcfs` and `//test/qemu`) are not
in the set. A baseline run of the same phases on the unmutated tree comes first.

### Outcomes

- **killed**: a test failed (Bazel exit 3), which includes a known-bug test
  that no longer finds its counterexample and a test that timed out (a mutant
  can blow the state space up). TLC is deterministic, so a kill is rerun
  (`--nocache_test_results`) only after a timeout (load can cause one): a rerun
  that passes makes it `flaky`.
- **survived**: every test passed. A finding.
- **invalid**: TLC itself failed rather than finding a violation: its exit
  status is not 0, 11 (deadlock), 12 or 13 (a violation) in the `tlc_test`
  runner's status line, or, for a test without that line (trace validation),
  the output holds a parse error (`Fatal errors while parsing`, `Semantic
  errors`) or an `Error:` line that is not a violation. Not counted as a kill
  or as a survivor; listed as `INVALID file:line in def: operator: first
  error` after the survivors, and in the table's `invalid` column.

### Operators

There is no parser. A conjunct-aware token scanner (`tla_module.h`,
`tla_junctions.h`) masks the comments and strings (offsets kept), tokenizes
with line, column and bracket depth, finds the definitions (a token at column 0
followed by `==`), the bulleted `/\` and `\/` lists (the first bullet at the
start of a line or after `IN`, `THEN`, `ELSE`, `:`, `==` ...; the others at the
same column and depth; nested lists, `LET`/`IN`, `\A`/`\E` and `IF` inside
items work), the inline chains `a /\ b /\ c`, and which definitions and items
are *effectful* (a primed variable, `UNCHANGED`, or a definition that has one,
transitively and through the modules a module extends). The unit tests
(`tla_operators_test`) run on `testdata/snippets.tla`, constructs copied from
`dcfs.tla` (bulleted lists, nested indentation, `LET`, `\A`, `\E`, `EXCEPT`,
primes, `UNCHANGED`, tuples, `Commit` calls), and on `dcfs.tla` itself
(brackets stay balanced, no site in a comment, ids stable under a move).

| operator | what it does |
|---|---|
| `negate` | a pure conjunct or disjunct `X` becomes `~(X)` (`negate-conjunct`, `negate-disjunct`); the condition of an `IF` (`negate-if`) |
| `drop-guard` | a pure conjunct of an action becomes `TRUE` (`drop-conjunct` in a predicate); an effect or a frame (`x' = e`, `UNCHANGED`, `Unchanged...`) is never dropped |
| `drop-disjunct` | a disjunct becomes `FALSE`: an item of the next-state relation (each name of `Next`, or a nested list) or of a predicate |
| `swap-junction` | `/\` and `\/` exchanged: all the bullets of a pure list, or all the operators of a pure inline chain at once (TLA+ has no precedence between them) |
| `relational` | `<` and `<=`, `>` and `>=`, `=` and `#`; not an assignment (`x' = e`) or an `EXCEPT` path (`!.f[k] = v`) |
| `constant` | a number to N+1 and N-1 (not a range bound or an index), `TRUE` and `FALSE`, a member of a set in `tla_sets.txt` (the regimes `"seq"`/`"metaprefix"`/`"ext4"`, a row's `Unknown`/`Absent`/`NoRow`, F's `"no"`/`"atime"`/`"mut"`) to its neighbours |
| `durability` | the second argument of a `Commit(row, sync)` call (the model's commit kinds: a normal commit, a synced one) goes to the other level, an expression to `FALSE` |
| `drop-step` | a `!.pc = "X"` becomes the label step X itself moves to (the step is skipped); an element of a tuple or sequence literal (none outside `UNCHANGED` in `dcfs.tla` today) |
| `swap-step` | two adjacent elements of a tuple or sequence literal |

What it cannot reach: operands of an infix chain mixed with a looser operator
(`a /\ b \/ c`, `\E x : P /\ Q`: where an operand ends needs the grammar, so
the chain is left alone), definitions not at column 0 and `a (+) b ==`
definitions, the order of two conjuncts (TLA+ conjunction commutes, so swapping
"two steps" means the elements of a sequence and the `pc` chain, which is where
this model sequences), operators or constants only the cfg decides (the
`Bug*` flags, the bounds), and the `Trace*.tla` event guards beyond what the
same operators find in them. A mutant TLC rejects is `invalid`, not a bug of the
tool: the scanner does not type-check.

### Arid

Comments (masked, so never mutated); a definition named by a `VIEW` line of any
`.cfg` beside the module (a mutated view hides or splits states; it is not an
under-specified property); the `def-regex` rules of `tla_arid.txt` (each with
its reason: the `View*` and `CrashImage*` definitions); and source marked in
the module itself:

```
\* mutation: arid begin the reason
...
\* mutation: arid end
x' = y   \* mutation: arid the reason (this line only)
```

A marker without a reason, an `end` without a `begin` or a `begin` never
closed is a tooling error. `tla_rules_test` covers each.

### Survivor workflow

Same as the C++ one: a `SURVIVOR` is a missing property or configuration. Look
at the definition and ask which behavior the mutant changes and which test
should have seen it: a guard no configuration exercises (`Requests` without
the request kind, a bound too small to reach it) needs a configuration; a
conjunct of an invariant that nothing falsifies needs a known-bug variant that
violates exactly it. An equivalent mutant (a guard implied by another, a state
the model cannot reach) goes in `equivalent.txt` with the reason, keyed by the
`.tla` file, definition, operator and text (`nth` as for C++); an arid place
in `tla_arid.txt` or with a marker. Do not add to `equivalent.txt` to make a
sweep pass: a survivor is the next step's finding.

### On a schedule and nightly

- **The rotation** (`mutation.yml`, the `tla` shards of `mutate`): every
  TLA+ mutant once a week, a seventh of them a night, `run --tier small` (see
  "The rotation" above). The nightly of `ci.yml` no longer sweeps the TLA+
  model; `changed --lang tla` remains for a hand run, which mutates every
  mutant of only the definitions whose lines a range touches (finer than "the
  modules": a push that touches a comment or a cfg runs nothing, and with no
  Bazel).

### First TLA+ run (2026-10-09, step 12.13)

A proving run of the tool, not a sweep: `generate --lang tla --modules
formal/dcfs.tla --seed 1 --per_function 2 --max_mutants 20` (1,351 candidates,
20 sampled, the operators in turn), `run --tier small`: the killers are the
small tier of `//formal/...` only (the medium tier, with the known bugs, would
turn most survivors into kills or into the same survivors at ten times the
cost). Run on a loaded 4-core machine in five invocations (a tool call lasts
ten minutes) with the baseline run once; an earlier sample of the same seed
contained a `swap-junction` of one inline operator of a three-operand chain,
which TLA+ rejects (`a /\ b \/ c` has no precedence: SANY's parse error,
INVALID: the tool now swaps all the operators of a chain at once), and the
seven mutants that sample shared with the final one were not rerun (same
text, same module). Nothing was added to `equivalent.txt`: the survivors are
the next step's findings.

| operator | killed | survived | invalid | suppressed | error | flaky | total |
|---|---:|---:|---:|---:|---:|---:|---:|
| constant | 2 | 0 | 0 | 0 | 0 | 0 | 2 |
| drop-conjunct | 0 | 2 | 0 | 0 | 0 | 0 | 2 |
| drop-disjunct | 0 | 2 | 0 | 0 | 0 | 0 | 2 |
| drop-guard | 2 | 0 | 0 | 0 | 0 | 0 | 2 |
| drop-step | 1 | 1 | 0 | 0 | 0 | 0 | 2 |
| durability | 1 | 2 | 0 | 0 | 0 | 0 | 3 |
| negate | 2 | 0 | 0 | 0 | 0 | 0 | 2 |
| relational | 3 | 0 | 0 | 0 | 0 | 0 | 3 |
| swap-junction | 0 | 2 | 0 | 0 | 0 | 0 | 2 |
| **all** | 11 | 9 | 0 | 0 | 0 | 0 | 20 |

20 mutants, 3,657 s of mutant time: 19.7 per hour (a kill costs 11 to 313 s,
a survivor 123 to 560 s, which is the whole small tier). The 9 survivors (small
tier only; the medium tier may kill some):

- `dcfs.tla:241` `TypeOK`: swap-junction `/\` -> `\/` (the list of type conjuncts)
- `dcfs.tla:517` `Serve`: swap-junction `\/` -> `/\`
- `dcfs.tla:651` `RDFromCode`: drop-step `"PD_read"` -> `"PD_commit"` (the retry skips a populate)
- `dcfs.tla:1060` `S2`: durability `FALSE` -> `TRUE` (the sync point's commit made synced)
- `dcfs.tla:1503` `FBehind`: drop-conjunct `d.fAttr # b.f` -> `TRUE`
- `dcfs.tla:1568` `Recover`: durability `FALSE` -> `TRUE`
- `dcfs.tla:1707` `Next`: drop-disjunct `UnlinkSyscall(p)` -> `FALSE`
- `dcfs.tla:1712` `Next`: drop-disjunct `AttrChangeSyscall(p)` -> `FALSE`
- `dcfs.tla:1826` `FileExactStrict`: drop-conjunct `mode = "up"` -> `TRUE`

The 11 killed ones were killed by `trace_*`, `litmus_*` and `limitation_*`
tests of the small tier. The `Next` survivors say that no small-tier
configuration needs the unlink or attribute-change syscall step (the medium
tier's `MC_small` does); `TypeOK` is checked only by the medium and large
configurations.

## Reading survivors

`SURVIVOR file:line in function: operator: diff` is one missing test: the
tests all passed with that behaviour changed. Look at the line, ask what
observable difference the mutation makes (a reply, a cache row, a trace line)
and whether a unit test (the `dir_cache_fs_test` harness, forged requests) or a
trace scenario can observe it. An equivalent mutant (a negated condition whose
both branches do the same, a `<` that only differs at an unreachable bound)
is noise: add it to `equivalent.txt` with the reason so it is skipped next
time; an arid place (a message, a log) goes in `arid.txt`.

## Why not mull

mull-project/mull has builds for LLVM 22 (0.34.1, `Mull-22-0.34.1-LLVM-22.1.2`,
a Ubuntu 26.04 `.deb`), but it does not fit: it instruments the program under
test and runs it on the host with the mutant switched on by an environment
variable, and our killers run dcfs and the tests inside a QEMU guest (the
instrumented binary would have to be mutated, and selected, inside the guest
from outside), its LLVM 22.1.2 plugin does not match the pinned clang 23.1.8
(a pass plugin must be built against the same LLVM), and it is a `.deb`, not
something Bazel fetches and verifies by sha256 on this host. A source-level
mutator that drives `bazel test` is the fit. (Dextool needs a D toolchain.)
The ideas are Google's (Petrovic and Ivankovic, "State of Mutation Testing at
Google" and "Does Mutation Testing Improve Testing Practices?"): arid nodes,
one mutant per line, sampling per function, and a per-change budget.
