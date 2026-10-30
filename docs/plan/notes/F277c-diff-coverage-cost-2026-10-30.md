# F277c: what diff coverage costs per merge (measured, 2026-10-30)

Question (Main): the pre-merge record should also hold the lane's
diff-coverage result, from CI's own tool,
`//tools/diff_coverage:diff_coverage_check`.
`docs/rules/process/reviewed-slices.md:85` and `tools/agents/README.md`
("diff_coverage_check") say
`.github/ci/coverage.sh --config=presubmit` is
"about 37 minutes warm". This note replaces that with numbers for this repo and
this machine, and says what each cheaper form catches and misses.

Everything ran in `lanes/lane-9`, branch `step-F277`, tip `f890d879` (the
brief said `ec23cd38`: the same commit subject, a rebase of it;
`git diff --stat HEAD ec23cd38` is empty, so the trees are the same). The tree
was clean at the start; the two probe edits below were reverted with
`git checkout --`. Nothing is committed.

## Result in one paragraph

- The full CI coverage run took **40:50** (2450 s) here, with the test cache
  off and the build cache warm. That is 272 tests executed (824 listed, 552
  skipped as incompatible with the coverage build). So "37 minutes" is the
  right order. A cold build cache would cost more; I did not measure it (the
  brief bars `bazel clean`).
- The diff-coverage tool itself takes **0.7 to 1.4 s** (4.5 s the first time,
  while Bazel analyses the package). It is not a cost.
- **Some merges need no coverage run at all.** The tool checks only `.cc`
  and `.h` files under `dcfs/`, `bench/` and `tools/`. This branch (F277, 16
  files, 2070 added lines) changes none: the tool says
  `ok: 0 changed lines checked`. The tests that read Python and docs are
  host-only (`HOST_ONLY_COMPATIBLE`, `test/qemu/host_only.bzl`) and are
  incompatible with the coverage build, so `bazel coverage` cannot run them
  either.
- For a change that does touch C++, running coverage **only on the tests that
  read the changed files** gave the **identical verdict** to the full run on
  the F207 range (the CI failure shape), in **35 to 42 s** instead of 41 min.
  The saving is real only when the lane's test cache is cold or the change is
  at a leaf; a change to a core file reruns almost everything either way
  (34 min, below).
- One hole to close before using the cheap form: **it fails open for
  `tools/` and `bench/` files that have no record in the report** (below). It
  fails closed for `dcfs/`.

## Load

`uptime` before and after each run (the machine had other lanes running, load
3 to 6 throughout; nothing else was started by me concurrently).

| Run | before | after |
|---|---|---|
| A1 (full) | 07:57:36, load 3.90 4.36 4.59 | 08:38:26, load 4.35 4.24 4.03 |
| C f207 | 08:39:07, 3.72 4.09 3.99 | 08:39:11, 5.02 4.36 4.08 |
| B2 | 08:40:45, 3.17 3.93 3.95 | 08:40:58, 3.33 3.94 3.96 |
| D (narrow filter) | 08:41:29, 2.76 3.73 3.89 | 08:42:03, 2.72 3.61 3.84 |
| D (CI filter) | 08:42:54, 2.81 3.45 3.77 | 08:43:36, 3.61 3.59 3.81 |
| A cached | 08:43:51, 3.42 3.55 3.79 | 08:44:03, 4.76 3.85 3.88 |
| A incr, leaf change | 08:45:07, 4.71 3.94 3.91 | 08:45:30, 5.93 4.30 4.03 |
| A incr, core change | 08:45:43, 5.32 4.22 4.00 | 09:19:43, 4.10 2.66 3.14 |

The machine has eight cores; the lane caps are four jobs and
`--local_test_jobs=1` for the coverage form.

## Table

"Build cache warm" below means the repository cache, the disk cache and this
lane's action cache were not cleaned (the brief forbids `bazel clean`); a
truly cold instrumented build was **not** measured. A1 hit 3229 action-cache
and 1835 disk-cache entries out of 3635 actions.

| | Form | Command (all through `bazel_gate.py`) | Tests run | Wall | Verdict of the diff tool |
|---|---|---|---|---|---|
| A1 | Full CI coverage, tests uncached | `.github/ci/coverage.sh --config=presubmit --test_output=errors --local_test_jobs=1 --nocache_test_results` | 272 of 824 | **2450 s (40:50)** | gate ok: dcfs lines 97.79%, branches 85.27% |
| A-cached | A1 repeated at once, tests cached | the same without `--nocache_test_results` | 0 | **12 s** | same numbers |
| A-incr leaf | A-cached after a one-function change in `tools/agents/lane_acceptance.cc` | the same | 2 | **23 s** | |
| A-incr core | A-cached after a one-function change in `dcfs/metadata_cache.cc` | the same | 159 | **2050 s (34:10)** | |
| C | the tool alone on A1's lcov, F207 range (1524 changed lines) | `bazel test //tools/diff_coverage:diff_coverage_check --//tools/diff_coverage:lcov=...:input_lcov --//tools/diff_coverage:diff=...:input_diff --test_output=all` | 1 | 4.5 s first, 0.9 s after | `FAIL: 153 uncovered (lines 29, branches 124, files 0) among 1524 changed lines` |
| C | same, cached | | 0 | 0.9 s | same (rc=3) |
| C | `HEAD~1..HEAD` (Python only) | | 1 | 0.9 s | `ok: 0 changed lines checked, none uncovered` |
| C | merge-base..HEAD (the whole F277 step, 16 files, no C++) | | 1 | 0.75 s | `ok: 0 changed lines checked, none uncovered` |
| B1 | affected tests of `HEAD~1..HEAD` (9 tests read `merge_lane_test.py`) | `bazel coverage ... -- <9 tests>` | 0 | 0.8 s, **fails**: all 9 are incompatible with the coverage build and explicitly named (`--skip_incompatible_explicit_targets` fixes that) | nothing to measure; the tool would check 0 lines anyway |
| B2 | affected tests of a small C++ change: `86a66294^..HEAD` on `lane_acceptance{.cc,.h,_runner.cc,_runner_test.cc}` | `bazel coverage --config=presubmit ... --instrumentation_filter='^//tools/agents[/:]' -- <2 tests>` | 2 | **13.5 s** | `ok: 30 changed lines checked` (same on A1's lcov) |
| D | affected tests of the F207 range `1f006f67^..cd6bc9f1` (11 files, 2708 added lines; 8 compatible tests) | same, `--instrumentation_filter='^//tools/agents[/:]'` | 8 | **34.8 s** | `FAIL: 153 uncovered (lines 29, branches 124, files 0) among 1524 changed lines`, **identical** finding list to C on A1 (`cmp` of the 153 lines) |
| D' | D with CI's own `.bazelrc` filter (no flag) | same without `--instrumentation_filter` | 8 | **41.7 s** | identical, 153 |
| FC | too few tests (only `lane_acceptance_test`) for B2's range | same | 1 | 6.7 s | `ok: 28 changed lines checked` (B2's range has 30): **a file dropped silently** |
| F277 | D over origin/main..HEAD of this step | none to run | 0 | 0 | `ok: 0 changed lines checked` |

The F207 range reproduces the shape of CI run 41034360552's failure locally:
CI said 164 uncovered, this says 153. The range here is the F207 commits
`1f006f67^` to `cd6bc9f1` (the last C++ commit of F207; no C++ changed between
it and this tip), not the push CI actually checked, which I could not see (the
run's log is not in the lane). So the gap of 11 is unexplained. The first lines
of the tool's output, the same in the A1 run and the D run:

```text
tools/agents/lane_acceptance.cc:96: branch 0.1 was never taken:   if (ErrnoOf(status) == ENOENT) {
tools/agents/lane_acceptance.cc:99: line has no hit:   return status;
tools/agents/lane_acceptance.cc:103: branch 0.1 was never taken:   return !text.empty() && absl::c_all_of(text, pred);
```

Per-file lcov summaries (`LF`, `LH`, `BRF`, `BRH`) of A1 and D with the narrow
filter are the same for every changed file, for example `lane_acceptance.cc`
LH 635 of 655 and BRH 363 of 442, and `lane_acceptance_runner.cc` LH 175 of 184
and BRH 93 of 138. B and D agree with A on the same range, so there is no
disagreement to explain.

The affected set is this query:

```text
let r = rdeps(//..., set(<changed files>)) in
tests($r except kind("test_suite", $r))
```

Without the `except`, `tests()` expands every suite that the changed file
reaches through `//tools:test_graph` and returned 534 tests for one Python
file. I used `rdeps` over the whole graph and did not call
`TestGraph.tests_reading` of `merge_lane.py`, because it needs the genquery
outputs under `bazel-bin` and the brief bars Bash from reading Bazel's output
tree. Both compute a file's readers, transitively, intersected with the tests;
that they agree was not tested.

## What each form catches and misses

**Full run (A).** CI's own form: the same filter (`.bazelrc:143`), the same
target set (`//...` less the two pjdfstest xfs/btrfs), the same tool. It
misses only what CI also misses: lines that a test covers only in a tier the
presubmit sizes do not run (large and enormous tests, tests tagged `manual`).
Cost: 41 min with the test cache off; 12 s when nothing changed; 23 s for a
leaf change; 34 min for a core `dcfs/` change (159 tests ran).

**Affected tests only (B, D).** `rdeps` finds every test that reads a changed
file, directly or through a library. By that construction a line that only a
test outside the affected set covers cannot occur, except for a test that runs
a binary the Bazel graph does not declare (not looked for). When the set is
too small (FC, my deliberately wrong set), a line of a file that has a record
shows as unexecuted and the check **fails closed**, as the brief expected.

**The fail-open case (FC).** `diff_coverage_check.record_required` demands a
record only for a non-test `dcfs/*.cc` (and for any `.cc` when the whole
report is empty). A changed `tools/` or `bench/` file with no record in the
lcov is skipped without a word. With `lane_acceptance_test` alone the lcov had
two files, the range's `lane_acceptance_runner.cc` was absent, and the tool
said `ok: 28 changed lines checked` where B2 checked 30. In CI the same holds
for a `tools/` file that no instrumented test links, so it is not new, but a
per-merge form that picks the test set can make it happen to a file that does
have tests. Close it in the wrapper: after computing the set, require an `SF:`
record for every changed non-test `.cc` under `dcfs/`, `bench/` and `tools/`
that any test of the set links, and refuse the merge when one is missing.

**An instrumentation filter limited to the changed packages (B2, D).** It gave
identical verdicts, at 35 s against 42 s with the repo's own filter. I expect
a trap, which I did not test: the inline lines of a changed header run in the
objects of its includers, and a package filter does not instrument an includer
in another package, so those lines would show as unexecuted (fails closed, but
noisy). The repo's own filter (no flag) costs 7 s more and is CI's filter, so
use it.

**Branches vs lines.** The tool checks both (`DA` and `BRDA` records); 124 of
the 153 F207 findings are branches. Any form that gives the tool the same lcov
checks both. A check of "changed lines have a hit" alone would have named 29 of
153.

**Differences from CI's numbers.** (1) The coverage gate (total against the
baseline) is not part of the subset forms, since a subset's total means
nothing; it stays in CI. (2) `coverage.sh` leaves out `pjdfstest_test_xfs` and
`_btrfs` unless `DCFS_CI_KVM=1`; it was not set here, so A1 left them out as
CI's non-KVM jobs do. Whether CI's coverage job sets it, I did not check.
(3) CI diffs `BASE..HEAD` of the push; a lane's range is merge-base..tip, so
the lane checks the whole branch at once.

**Python, shell, docs, TLA.** Nothing measures them: there is no lcov for
them, the tool ignores them, and their tests are incompatible with
`bazel coverage`. A merge of such a step cannot fail diff coverage.

## Recommendation

The cheapest form that still catches CI's failure shape (changed C++ lines and
branches with no hit):

1. Take the changed files of `merge-base..tip` the way the tool does: `.cc` and
   `.h` under `dcfs/`, `bench/` and `tools/`. **If there are none, record
   "diff coverage: 0 changed lines" and run nothing.** Cost 0 s. This covers
   F277 itself and any process, docs, Python, shell or formal step. (How many
   of the lane merges that is, I did not count.)
2. Otherwise compute the affected tests with the query above, and run
   `bazel coverage` with `--config=presubmit`, `--keep_going` and
   `--skip_incompatible_explicit_targets` on those tests, with the repo's own
   filter. The last flag drops the host-only tests that the coverage build
   makes incompatible; without it Bazel refuses the named targets (B1). I
   found that flag by trial, not in the docs. Then apply the `awk` filter of
   `coverage.sh` to `_coverage_report.dat` and run the tool on that lcov and
   on `git diff --diff-algorithm=myers -U0` of the range. Do not pass
   `--nocache_test_results`: with Bazel's test cache a rerun of an unchanged
   tree took 12 s. Measured: 13.5 s for a 4-file C++ change; 35 to 42 s for
   the 11-file F207 range, with a CI-identical verdict; about 34 min when a
   core `dcfs/` file is in the range (159 tests ran, against 41 min for the
   full run, so no subset form helps there).
3. Put in the record the range, the changed-line count, the verdict and the
   tool's last line, and make `merge_lane` refuse on exit 1 or 2 of the tool,
   and on a changed non-test `.cc` that has no record in the lcov (the
   fail-open case above).
4. The full `.github/ci/coverage.sh` stays CI's. It is the backstop for what a
   subset cannot see (a test that runs an undeclared binary, the baseline
   gate).

Limits to state wherever the record is described: step 2 can be wrong about a
test that runs a binary the graph does not declare; for `dcfs/` it cannot turn
a CI failure into a pass, because a file with no record is named; for `tools/`
and `bench/` it needs the record guard of item 3.

## Mistake of mine, for the record

My first two attempts at A (about 3 hours) measured nothing. I put a shim named
`bazel` first on `PATH` so that the plain `bazel` in `coverage.sh` would go
through `bazel_gate.py`, and the gate's own `os.execvp("bazel", ...)` found the
shim again: a process that exec'd itself at 100% of a core, with no Bazel ever
started. I found it by seeing the Bazel server idle and `/proc/PID/exe` still
`python3`. The shim now names `/usr/bin/bazel`. The gate is not at fault (it
is off, `DCFS_BAZEL_GATE` unset, for a `coverage` command), but a `bazel` on
`PATH` that wraps back into the gate loops forever; a guard that notices
`argv[0]` resolving to the gate's own wrapper would be cheap. I changed nothing
in the gate.

The files are in `.review/` (gitignored): `A1.lcov`, `D-f207.lcov`,
`D-f207-cifilter.lcov`, `d_*.diff`, and the logs `A*-coverage.log`, `B*.log`,
`C-*.log` and `D-*.log`.
