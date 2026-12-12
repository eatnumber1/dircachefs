<!-- SPDX-License-Identifier: PolyForm-Noncommercial-1.0.0 -->
# Agent tools

Machine guards for the agents that work on dcfs: the Bash guard and the
Bazel gate. They are not part of dcfs: nothing in the dcfs build or tests
depends on them. The old process tooling (foreman, admission, review
verdicts, merge queue, dashboard) was deleted on 2026-12-10, when russ
dropped that process.

### The pre-merge record

The lane's pre-merge tier is one command, with no hand-picked targets
(`docs/plan/notes/test-regime-2026-10-29.md`, "The production path", step 1):

```
cd ~/Sources/dircachefs/lanes/lane-N
python3 -I tools/agents/bazel_gate.py bazel test --config=presubmit //... \
    > .review/presubmit.log 2>&1
```

It runs every small and medium test (`test:presubmit` in `.bazelrc`) that a
wildcard pattern selects, cached. main then fast-forwards to the exact tree
that was tested, so nothing runs again after the merge. A hand-picked set
(`//tools/...`, `//third_party/debian/...`) once missed
`//test/qemu:cov_objects_test`, which reads `//tools/agents:BUILD.bazel`
(found at F207-w2); `premerge_set_test` keeps that case, over the real test
graph.

**What writes the record.** `bazel_gate.py` recognises exactly that command
(`premerge.is_premerge_command`). It then supervises Bazel instead of
`exec`ing it, and adds `--build_event_json_file`
(a temporary file outside the checkout). When Bazel exits 0, the lane's git
tree is clean at the start and at the end (`git status --porcelain` empty,
untracked files included, ignored ones not; a git failure is a failure) and
HEAD has not moved, it writes `premerge/<tree>.json` in the dashboard
directory (`DCFS_DASHBOARD_DIR`, default `~/.cache/dcfs-dashboard`, where
`merge_lane` keeps its records), keyed by `git rev-parse HEAD^{tree}`:

```
{"tree": "...", "commit": "...", "result": "pass",
 "date": "2026-10-30T12:00:00Z", "command": "python3 -I tools/agents/...",
 "listed": 353, "executed": 353, "skipped": 3, "marker": true,
 "tests": {"small": {"executed": 12, "cached": 301},
           "medium": {"executed": 0, "cached": 40}}}
```

`listed` is the tests of the tier that Bazel configured and did not skip,
`executed` the tests with a result, **a cached result counted as one**, and
`marker` is the completion marker. `tests` is the same results by size, with
the ones that ran apart from the cached ones. See "The record is evidence"
below for what the three mean to `merge_lane`. A run that changes C++ also
carries a `coverage` part, written after these two writes (see "The
diff-coverage part").

Each write is atomic (a temporary file in the same directory, `fsync`,
`rename`) and nothing is timed. There are two writes: the record with
`"marker": false`, and then, after Bazel's exit and the parse of its summary,
the same record with `"marker": true`. A dirty tree, a moved HEAD or a
failing Bazel writes nothing and the gate says why on stderr
(`no premerge record: ...`). A run on a dirty tree still runs the tests, for
development; only its record is withheld. Any git work tree with a
`MODULE.bazel` at its root counts, the main checkout too: the record is for a
tree, not for a lane.
A record is never written for a failure, so an older pass of the same tree
stands.

**Why the build event file.** Bazel's own summary line ("Executed 3 out of 340
tests: 340 tests pass.") has no sizes, and it is an INFO line that
`--ui_event_filters=-info` (the `agent` config) drops. It is also the line that
reads as zero for a run taken whole from the cache ("Executed 0 out of 19
tests: 19 tests pass."). The build event protocol has each test's size
(`TargetConfigured.test_size`), its runs and cache hits
(`TestSummary.total_run_count`, `total_num_cached`;
`build_event_stream.proto`, https://bazel.build/remote/bep) and the targets
Bazel skipped (`TargetComplete` aborted with reason `SKIPPED`: an incompatible
target, which gets no result). A test whose runs were all cached counts as
cached, and a cached test is a result. The listing is the configured tests of
the tier's sizes (`PRESUBMIT_SIZES`, `.bazelrc` `test:presubmit`) less the
skipped ones: a test of another size is configured too and not run. If the
file cannot be read or has no event, the record says `"tests": "unknown"` and
`merge_lane` refuses it as `unparseable`.

**The record is evidence** (`docs/rules/process/fail-no-answer.md`). A check
that ran on nothing, or did not finish, is no answer, not a pass. The record
is the lane's evidence and `premerge.problem` is the check; it reads the
parts of the combined merge-gate model's `Check` (`list`, `exec`, `marker`,
`fp`; `EvValid` in the model of commit `3308282b`, which the current
`formal/mergegate_combined.tla` no longer names: the trace spec of the next
model slice re-adds it).

**Trust.** The record is self-attestation, not proof. It is a file in the
dashboard directory that the lane writes under its own user, and `merge_lane`
checks its shape, not who wrote it. Deliberate forgery (a hand-written record,
a fake `bazel` on `PATH`, a narrowing flag in `user.bazelrc`) is out of scope
here; the deciding review, the orchestrator and CI are the net behind it. The
check is made to catch honest mistakes: a hand-picked set, a run that tested
nothing, a run that did not finish, a record of another tree.

| Shape (`reason`) | Part | The record | Why it is no answer |
|---|---|---|---|
| `empty` | `list` | `listed` is 0 | nothing was listed, so nothing failed |
| `count_mismatch` | `exec` | `executed` is not `listed` (fewer or more) | a test with no result, or a result with no test |
| `no_marker` | `marker` | `marker` is not `true` | the run was killed after the first write, or an old format |
| `stale_tree` | `fp` | `tree` is not the tree of the tip, or there is no record for the tip's tree | main moved since the run |
| `unparseable` | | not JSON, not an object, a count that is no count, a result that is not `pass`, a file that cannot be read, sizes that do not add up to `executed` | a record that cannot be read is not read as a pass |
| `coverage_missing` | `coverage` | a merge that changes C++ and a record with no `coverage` part, one with no marker, of another version or unreadable | the run ended before the part, or an older gate wrote the record |
| `coverage_stale` | `coverage` | the part is of another tree, or never saw a C++ file the merge changes | the part measured another change |
| `coverage_stale_base` | `coverage` | the part's `base` is not the merge base of main's tip and the tip being merged (a stale `origin/main` gives an older one) | the part measured another range than the one that lands: the message names the base it has and the base it should have |
| `no_lcov_record` | `coverage` | `no_record` is not empty: a changed non-test `.cc` has no record in the report | no test that ran links it, so none of its lines ran |
| `uncovered` | `coverage` | the tool exited 1 | changed lines or branches have no hit |
| `coverage_error` | `coverage` | the tool exited 2, or `bazel coverage`, the test graph or the tree failed | no verdict |
| `coverage_deferred` | `coverage` | the policy switch was `defer` for core code | "deferred coverage is not available yet" |

The tests of the sizes must add up to `executed` too (else `unparseable`). A
fully cached run with 19 listed and 19 cached results is an answer; a
parser that took "Executed 0" for the count of results would see 0 of 19, and
`premerge_test` has the case.

**What `merge_lane` does.** A merge is refused unless
`premerge/<tree>.json` exists for the tree of the branch tip and
`premerge.problem` has nothing against it (the table above). The tree of the
tip is the tree main fast-forwards to, so a record of an earlier tree is
refused as `stale_tree`. The message names
`docs/rules/process/fail-no-answer.md`, the shape in backticks, the command
above and the lane's directory. A merge that changes C++ (`premerge.is_code`
over its own changed files) is also judged by `premerge.coverage_problem`, on
the `coverage` part (the shapes below the first five). The record belongs to
the tree: a reworded or rebased commit with the same tree needs no new run.
Every merge needs a passing pre-merge record for its exact tree (every merge,
docs included: russ, 2026-11-01: "docs are code"). `--check` reports a missing
record as a reason and changes nothing.

**The trace of the evidence.** With `DCFS_EVIDENCE_TRACE` set to a file, both
tools append one JSON line per event (one `O_APPEND` write each; `s` is the
step, the branch less `step-`). It is a file of its own, not
`DCFS_MERGE_TRACE`, because `formal/MergeTrace.tla` rejects an event it does
not know. The events stand for the actions of
the evidence actions of the combined merge-gate model (of commit `3308282b`;
the current `formal/mergegate_combined.tla` does not name them yet, the trace
spec of the next model slice does):

| Event | Written by | Fields | Model action |
|---|---|---|---|
| `record` | `bazel_gate.py`, once per write of the record | `tree`, `listed`, `executed` (null when the summary was unreadable), `marker`, `coverage` (the verdict of the part that write carried, else null) and `coverage_marker` | the lane's run: `Fresh`, or `RunBad(m, "empty")` and `RunBad(m, "nomarker")`; the model has no coverage part, so these two fields are outside it |
| `check_accept` | `merge_lane` (a merge, not `--check`) | `tree` | `EvValid(m)` where `Land(m)` follows |
| `check_refuse` | `merge_lane` (a merge) | `tree`, `reason`: `empty`, `count_mismatch`, `no_marker`, `stale_tree`, `unparseable`, `coverage_missing`, `coverage_stale`, `coverage_stale_base`, `no_lcov_record`, `uncovered`, `coverage_error` or `coverage_deferred` | `~EvValid(m)`, then the lane's `Redo(m)` |

### The diff-coverage part

CI checks that every line and branch a push adds or touches has a hit
(`diff_coverage_check`, below). The pre-merge record holds the same answer for
the lane's change, so that a merge does not wait for CI to say it. The form
and its cost are measured in
`docs/plan/notes/F277c-diff-coverage-cost-2026-10-30.md`: the full CI run took
40:50 here (the "37 minutes" that this document used to say), the affected
tests of a small C++ change 13 to 42 s, a change with no C++ nothing, and a
core `dcfs/` change about 34 minutes whatever the form.

**What runs**, in `bazel_gate.py`, right after the presubmit command exits 0
on a clean tree and its record is written (`premerge.Run.cover`), inside the
same Bazel claim, with the same startup options and caps, and with signals
reaching what it starts. The tree must be clean again at the end.

1. **No changed C++** (no `.cc` or `.h` under `dcfs/`, `bench/` or `tools/`
   that `git diff` of the merge base and HEAD adds or changes: the files the
   check reads, `premerge.is_code`): verdict `none`, "0 changed lines",
   nothing is run, cost 0. That is a step of Python, shell, docs or formal.
2. **Changed C++:** the affected tests are `TestGraph.tests_reading` of
   `merge_lane.py` over `//tools:test_graph` and `//tools:test_list`, in the
   presubmit tier (`bazel_gate.affected_tests`): the same function and data
   as the broken-main rule's, not a second `rdeps` query, so that the gate and
   the merge cannot disagree. Bazel builds the two outputs
   (`bazel build`) and `bazel info bazel-bin` says where they are; the tool
   cannot query from inside `bazel run`, which is why `merge_lane` itself
   never runs tests and the step runs here instead. Then `bazel coverage` runs
   the tests (`premerge.COVERAGE_ARGS`: `--config=presubmit`, `--keep_going`,
   `--skip_incompatible_explicit_targets`, `--test_output=errors`), with the
   repo's own instrumentation filter (`.bazelrc`, `coverage`) and the test
   cache on; the report of any earlier run is removed first (a run that finds no
   test leaves the old one); `.github/ci/filter_lcov.sh` cuts the report as
   `coverage.sh` does (one script, both call it); and
   `bazel run //tools/diff_coverage:check -- --base=MERGE_BASE --lcov=REPORT`
   runs the check as CI does (`premerge_test` compares the call with
   `ci.yml`). It reads the combined report where `bazel coverage` wrote it
   and makes the `git diff --diff-algorithm=myers -U0` of merge base and HEAD
   itself, in memory: the step writes no file, so the tree is byte-identical
   before and after it, ignored files included (`premerge_test` snapshots it).
   Its exit status is the verdict: 0 ok, 1 uncovered, 2 no verdict.
3. **The base** is `git merge-base HEAD origin/main`, taken after a fetch of
   main into that ref (`premerge.fetch_main`, refspec `BASE_REFSPEC`, forced):
   main's tip as `origin` (the main checkout) has it now, not the ref as the
   lane's last fetch left it. A fetch that fails is a part with verdict `error`
   and no `base` (`coverage_error`), never a fall back to the stale ref. The
   ref in `DCFS_PREMERGE_BASE` is a test's override: it is read as it is, no
   fetch is made, and `merge_lane` refuses its base unless it is the merge base
   of main and the tip. A lane whose `origin/main` was behind main used to
   measure a larger range than the change that lands (main's commits since
   counted as the lane's).

**The part**, in the record (`coverage`):

```
{"version": 1, "marker": true, "tree": "...", "tip": "...", "base": "...",
 "changed_cc": ["tools/agents/a.cc"], "changed_lines": 30,
 "verdict": "ok", "tool_exit": 0,
 "tool_last_line": "diff_coverage: ok: 30 changed lines checked, none ...",
 "no_record": [], "tests": ["//tools/agents:a_test"],
 "lcov": {"tools/agents/a.cc": {"LF": 20, "LH": 20, "BRF": 6, "BRH": 6}},
 "policy": "run", "reason": null}
```

`verdict` is `none`, `ok`, `uncovered` (the tool exited 1), `error` (the tool
exited 2, or `bazel coverage`, the test graph, git or the tree failed: `reason`
says which) or `deferred`. `no_record` lists the changed non-test `.cc` files
that the tool names as having no record in the report. The part has its own
completion marker: it is written once when nothing ran (`none`, `deferred`,
an error before the run) and in two writes otherwise, the first with
`"marker": false` before anything runs, so a run killed in between leaves a
part that `coverage_problem` refuses as `coverage_missing`. The command exits 1
when the verdict is not `none` or `ok`, and prints the tool's findings.

**What `merge_lane` asks** (`premerge.coverage_problem`), for a merge whose own
changed files (`old..tip`) include C++: the part is there, finished and of this
`version`; its `tree` is the tip's tree; its `base` is the merge base of main's
tip and the tip (`git merge-base`; for a fast-forward, main's tip), so the
range is exactly the change that lands (`coverage_stale_base` otherwise; the
tree key cannot tell it: main can take a commit that changes no file, and the
lane's rebase on it keeps the tree the part is of); every changed C++ file
of the merge is in `changed_cc`; `no_record` is empty; and the verdict is `ok`.
The shapes are in the table above.
**A record of the F277/F277b code has no part**, so it lands a merge with no
changed C++ and only that: for one that changes C++ it is `coverage_missing`,
and running the pre-merge command again on the same tree writes the whole
record anew, part included. A change of the part's format is a new `version`,
and the older records are read the same way (missing).

**The fail-open case (closed in CI too).** `diff_coverage_check` demanded a
record only for a non-test `dcfs/*.cc`; a changed `tools/` or `bench/` `.cc`
that the report had no record of was skipped without a word, and a per-merge
run on too few tests could pass it. The tool now names it under every prefix
(`no coverage record`, listable in `docs/coverage.md` by the text
`(no coverage record)`), so CI refuses it too. That tightens CI: a change to
a `main` that no instrumented test links now needs its row. The gate records
the same files in `no_record`, and `merge_lane` refuses them as
`no_lcov_record`.

**The policy switch** (russ decides the policy). `DCFS_COVERAGE_POLICY` is
`run` (the default: the step runs, however long) or `defer`. For a change that
includes core code (a non-test `.cc` or `.h` under `dcfs/`, whose tests make
the step take about 34 minutes), `defer` records verdict `deferred` with the
reason and runs nothing, and `merge_lane` refuses it as `coverage_deferred`:
"deferred coverage is not available yet", because the verifier that would
own it does not exist. The switch is there so that the choice is one value
and nothing drops coverage silently. Any other value is an error. A change
without core code is unaffected by `defer`.

**Limits.** Outside the diff-coverage part, and covered only by the presubmit
test run and by CI's full coverage: C++ under `third_party/` (for example
`third_party/debian`'s `sha256`, which the
`.bazelrc:143` filter does not instrument, F276), and changes to `.bzl`,
`BUILD`, `BUILD.bazel` and `MODULE.bazel` files (not C++, though they can change
what is instrumented or which tests run). A step that changes only these
records "0 changed lines". CI has the same blind spot.

The affected set can be wrong about a test that runs a binary the
graph does not declare; for `dcfs/` it cannot turn a CI failure into a pass,
because a file with no record is named. The coverage gate (the total against
the baseline) stays in CI, and so does the full `coverage.sh`, as the
backstop. `docs/coverage.md` exemptions apply as in CI.

**What it does not change.** The large and enormous tiers are not in this
tier; when they run, and that the merge gate needs no result from them, is in
`docs/rules/process/broken-main-blocks-merges.md`.

**Which command lines are the pre-merge run.** Flags are read in their
`--name=value` spelling only (a value in a separate word is not guessed), and
each flag has one spelling: a bare flag takes no `=value` (`--keep_going=yes`
is refused) and a valued one needs it (a bare `--cache_test_results` is
refused). Anything not in the table makes the run NOT a pre-merge run: it runs
as it was asked and writes no record. `premerge_test` checks that the table
names every allowed flag as `premerge.py` spells it.

| Flag | Decision | Why |
|---|---|---|
| `test`, `--config=presubmit`, the pattern `//...` | required, once each | the tier and the whole set |
| `--config=agent` | allowed | only quiets the output |
| `--output_base=`, `--output_user_root=`, `--batch`, `--nobatch` (startup) | allowed | where Bazel's state is |
| `--test_output=`, `--ui_event_filters=`, `--test_summary=`, `--curses=`, `--color=`, `--show_result=`, `--progress_report_interval=`, `--noshow_progress`, `--show_progress`, `--verbose_failures`, `--noverbose_failures` | allowed | what is printed |
| `--local_test_jobs=`, `--jobs=`, `--local_resources=` | allowed | how many run at once |
| `--keep_going`, `-k`, `--nokeep_going` | allowed | all tests still run; exit 0 still means all passed |
| `--nocache_test_results`, `--cache_test_results=` | allowed | an uncached run runs more, never fewer |
| `--test_tag_filters=`, `--test_size_filters=`, `--test_lang_filters=`, `--test_timeout_filters=`, `--test_filter=` | refused | narrow the set |
| `--build_tests_only` | refused | the build no longer covers non-test targets |
| a second pattern, a `-//pkg/...` pattern, `--`, `--target_pattern_file=`, no pattern | refused | not `//...` |
| `--config=fast`, `--config=asan`, any other config | refused | another tier or another build |
| `--test_arg=`, `--test_env=`, `--test_timeout=`, `--define=`, `--copt=`, `--platforms=`, `-c`, `--compilation_mode=`, `--action_env=` | refused | change the tests, the build or the verdict |
| `--runs_per_test=`, `--flaky_test_attempts=` | refused | change what a pass means |
| `--build_event_json_file=` | refused | the gate adds its own |
| `--bazelrc=` and every other startup option | refused | can add any flag |
| any flag not named here | refused | an unlisted flag may narrow the set |

The command line is what is checked; a flag in an rc file (`user.bazelrc`) is
not seen, but the counts in the record are: a record whose counts are far below
`//tools:test_list`'s presubmit tests shows it.

Tests: `premerge_test.py` (the classifier table, the build event counts, the
record against real git repositories, `problem` and `coverage_problem` shape by
shape, the coverage step against a fake Bazel with the real check and filter,
`bazel_gate.py` as a process with a fake `bazel` and a lock directory of the
test's own, and its trace), `merge_lane_test.py` (`PremergeTest`: one refusal
per shape, with its message and its trace event) and `premerge_set_test.py`
(the set, and the affected tests over the real graph).

## bazel_gate

The gate is always on: no environment variable, argument or other switch turns
it off (F214; `DCFS_BAZEL_GATE`, which did, is deleted, and
`NoSwitchTest` in `bazel_gate_test.py` runs a heavy command under many names of
a switch to show that each takes its units; the model's cell
`known_bugs/gate_disabled` is the record of what the switch was). A test that
runs the gate gives it a lock directory of its own, the `directory` argument of
`main` (a process: `python3 -I -c` over `bazel_gate.main(argv, directory)`), so
that it neither waits for the units of the host nor holds them
([rule](/docs/rules/process/parallelism-and-budget.md)).

Weighted admission for heavy Bazel clients, shared by every lane (F180,
step 25.179). Invoke it directly, not through `bazel run`:

```bash
python3 -I tools/agents/bazel_gate.py test --config=fast //tools/...
python3 -I tools/agents/bazel_gate.py bazel build //dcfs:dcfs
python3 -I tools/agents/bazel_gate.py bazelisk test //tools/agents/...
```

The wrapper forwards startup options,
program arguments after `run --`, exit status and signals. It writes the
pre-merge record when the command is `test --config=presubmit //...`, the one
command it supervises to record its result: see merge_lane, "The pre-merge
record". It refuses (exit 1, naming the file) to run a `bazel` that is a
wrapper of itself: the file that exec would find (`shutil.which` over `PATH`)
is a script, with a `#!` line, whose text names `bazel_gate`. A shim named
`bazel` first on `PATH` that runs the gate once made the gate's own
`os.execvp("bazel")` find the shim again, and two processes exec'd each other
for hours with no Bazel started (F277c). Name the real Bazel by path
(`python3 -I tools/agents/bazel_gate.py /usr/bin/bazel ...`) or put it first
on `PATH`.
`build`, `test`, `run` and `coverage` take units;
`query`, `cquery`, `aquery`, `info`, `shutdown` and `version` take none.
`help` and `license` are also unmetered, and so are the commands that run
no action and start no compile or test worker (read from `bazel help` and
`bazel help COMMAND` of Bazel 9.2.0): `clean` (with or without `--expunge`;
a `clean --expunge` once waited 39 minutes for two units, 2026-10-31),
`dump`, `canonicalize-flags`, `mod`, and `fetch` and `vendor`, which
download repositories as a query's loading does. `mobile-install` and
`print_action` build as `build` does and cost full weight like any
command not named here. Any unrecognized or missing
subcommand conservatively costs full weight and requires the wrapper in
bash_guard. Both use the same conservative command parser, not a copy of
Bazel's startup-option table. Use self-contained `--name=value` startup
options. Bare startup options other than `--batch`/`--nobatch` are ambiguous:
they cost a full slot, the guard refuses unwrapped invocations, and the
wrapper refuses execution with a diagnostic rather than guessing the
command boundary. Even a value spelled `query` cannot grant
free admission. See Bazel's [startup options](
https://bazel.build/reference/command-line-reference#startup-options).

**Budget:** the host has eight cores; lane `user.bazelrc` caps are four jobs,
four local CPUs and two local test jobs. Two four-CPU invocations fit. Split
each full slot into two two-CPU units: **four units total, two per full
invocation, one per light invocation**. Builds are light. Agent-tool tests
are host-only and light; other tools selections get one unconfigured query
over `tests(set(TARGETS))`, filtering test launcher `srcs` for `run-qemu.sh`
and formal test labels. It expands suites but traverses no dependency graph,
does no configured analysis and builds nothing. An error costs full weight.
The exact `--config=fast //tools/...` selection is also light, as specified
by F180 (`docs/plan/followups/F180.tsv`), and skips the query. This is a narrow
policy exception despite that wildcard's small QEMU tests; adding an explicit
guest target still costs full weight. No query is needed for obvious guest or
agent-tool selections. Relative,
external, target-pattern-file and unknown selections conservatively cost
full weight, as do `//dcfs`, `//test/qemu` and `//formal` test runs. Apart from
the explicit fast-tools exception, filters do not discount a selection.

Caps are appended after the caller's Bazel arguments (before `run --`):
light invocations get `--jobs=2 --local_resources=cpu=2`, full invocations
get four of each, and both get `--local_test_jobs=2`. Charging a light build
less without reducing its four compiler jobs would admit sixteen jobs on
eight cores. These are scheduler budgets, not OS CPU isolation; an arbitrary
`bazel run` program can itself start work outside Bazel's scheduler. The
wrapper does not rewrite Bazel invocations inside scripts or arbitrary
programs, and the hook is not a security boundary.

**Remote invocations** (russ, 2026-12-11: charge a remote run less *and*
reduce its local work; then "why limit parallelism of remote runs at all?").
Only local work needs a bound. A `build`, `test` or `coverage` that names
`--config=remote` (or `--config remote`; `.bazelrc` sends compiles and most
tests to BuildBuddy) is classified by one unconfigured query,
`selection_runs_locally`, over its targets and their tests: does any carry
a tag that keeps it off an executor (`no-remote-exec`, which is the only one
the repo sets, in `BUILD` files, `qemu_test.bzl` and `formal/trace.bzl`; also
`no-remote`, `local` and `exclusive`)? If none does, and every flag is a
selecting, filtering or reporting one (`FREE_FLAGS`: `--config=remote`,
`--config=fast`, `--keep_going`, `--build_tests_only`, `--nocache_test_results`,
`--noshow_progress`, `--test_output`, `--test_filter`, `--test_tag_filters`,
`--test_size_filters`, `--test_arg`, `--test_env`, `--color`, `--curses`,
`--remote_download_regex`, the flags the history gate and `test_first` pass),
it **reserves nothing**, as `query` does. Any other flag (`--remote_executor=`,
`--spawn_strategy`, `--strategy`, another `--config`, `--jobs`) may undo remote
execution, so the selection reserves a full slot. So does one with a local
tag, a failed query, or a selection that cannot be read (no targets,
`--target_pattern_file`): **two units**, as a local test run, and it fails
closed. It gets `--local_resources=cpu=4 --local_test_jobs=2`, so two
guests of two vCPUs run at once (at one unit and `cpu=2` they ran one at a
time, which made a landing's gate the slowest run here; russ, 2026-12-11).
An unmetered one gets `cpu=2` as a backstop. Each cap is only lowered, and
there is **no `--jobs` cap**: `--jobs` bounds remote actions too, so the
config's `--jobs=64` stays, and local actions and tests are bounded by the cpu
resource (`bazel help test`, `--local_resources`).
Arithmetic: a unit is two CPUs, and a local test claims at most `cpu:2`
(`CONCURRENT_CPUS` in `test/qemu/qemu_test.bzl`; the bound relies on it), so
two metered remote invocations use at most 2 x 4 = 8 CPUs, the host's cores,
and an unmetered one runs no local test: its only local load is the Bazel
client.
The only non-test target with a local tag is the genrule
`//tools:cc_toolchain_probe` (one compiler probe, light); a build, or a
remote test whose data reaches it, runs that action unmetered: the query does
not follow dependencies. A `run` keeps its weight, as
its program runs outside Bazel's resource manager, so no cpu cap bounds it.
An invocation without `--config=remote` is charged and capped as before.
`bash_guard.py` refuses an unwrapped `--config=remote` command like any other
heavy one (russ, 2026-12-11), so agents' remote runs go through this gate.

**A cap only lowers.** Bazel takes the last occurrence of a flag ("When
specified multiple times, the last instance wins", [user manual](
https://bazel.build/docs/user-manual), "Options"), so the gate
reads the caller's last `--jobs` (or `-j`), `--local_test_jobs` and
`--local_resources=cpu=` (as `--name=value` or `--name value`; a flag's
value, such as `--test_arg`'s, is not a flag) and appends the caller's own
value when it is a positive number below the cap, else the cap. A value the
gate cannot compare gets the cap: Bazel reads `auto`, `HOST_CPUS` and
`HOST_RAM` with an optional `[-|*]<float>` (the [command-line reference](
https://bazel.build/reference/command-line-reference), `--jobs`,
`--local_test_jobs`, `--local_resources`), and `0` for `--local_test_jobs`
leaves the test jobs to the local resources. Zero for the other two gets the
cap as well, as a conservative choice. Other resources of `--local_resources`
are not capped. A value that comes from a `--config` or an rc file is not
seen.

**Crash safety:** `/tmp/opencode/dcfs-bazel-slots/` is a fixed local shared
directory, independent of lane, HOME or TMPDIR. `admission` serializes
weighted acquisition, preventing partial-acquisition deadlock. A bounded
nonblocking scan takes the free `unit-0` through `unit-3` files; if that is
not enough, the caller **keeps what it took and keeps admission**, and waits
on every unit it found occupied at once (below, "The wait"): a thread per
unit blocks in `flock(LOCK_EX)` on a file description of its own. The unit of
each call that returns is the claim's, until it has its weight. The scan is
bounded by four files; there is no timer, sleep or poll/retry of work. A
partial claim held across the wait is safe because nobody else can hold one:
admission is held, so no other claim has started, and the holder of a unit
needs no admission to release it, since an admitted client only runs and
exits. The one holder that would need it is a gate that started a gate (below,
"A gate under a held claim"), which the gate refuses. A `bazel run`'s program
holds no unit (below), so a nested gate does not wait for its parent. A
signal during the wait raises `AdmissionCancelled` in the claim's own wait;
the descriptors close, and the units and admission go with them. SIGKILL or a
crash of the waiter is the same, the kernel removing the locks; its threads
die with it.

**Order.** The claims are served in the order of admission: a claim that does
not fit stays at the head of the line, and a claim that comes later (a light
one included) queues for admission behind it. Until 2026-10-31 a waiter let go
of admission and blocked on the lowest occupied unit; flock has no FIFO, so a
full-budget claim, which needs two units free at once, was overtaken for ever
by the one-unit claims that kept arriving and leaving. The incident: one full
presubmit and two lights held the four units, eight gates waited (two
presubmits, a TLC run, `//formal/...` and a `bazel clean --expunge` that
waited 39 minutes), and the host was at a load of 6.4 on 8 cores.
`formal/gate_stream.tla` models the stream: the gate before
(`BugAdmitWhileWaiting`) starves a full claim beside lights that begin again
(`known_bug_gate_full_starved_test`), and the gate now ends it
(`gate_full_not_starved_test`). Neither the model nor the code orders the
callers that wait for admission among themselves (flock(2) promises no order
to the callers blocked on one lock); the model assumes strong fairness for
admission: a gate that can take it again and again takes it.

**The queue in front of admission** (`gate_queue.py`, `gate_queue_test.py`;
2026-11-07). The wake-up order of admission left a land's full claim waiting
two hours on 2026-11-06 (19 gates competing, nothing landed for three). A claim
takes a ticket (a file in `queue/`, or `queue-land/` for the pre-merge
run, with an exclusive flock held while the claim lives) and calls for
admission only when no live ticket of its class is below its own; it waits on
the nearest live one with a blocking flock, and the kernel wakes it when that
owner ends (a ticket of a dead claim is a lock anyone can take, and is
removed). A land holds `lands-waiting` shared from its arrival until it is
admitted, and any other claim takes it exclusive, at the head of its queue,
before it calls for admission: it passes only while no land waits. So a land
waits for at most the claim that already called for admission. Lands go
ahead of every other claim (Main, 2026-11-06), so the others are not
starvation-free: while a land waits, the head of the others waits, and a land
that comes back each time keeps it waiting (the model's `Returning`). The
waits are not steps of `formal/gate.tla` (they stutter);
`formal/gate_order.tla` models them, with the two known bugs `unordered`
(any waiter passes) and `fifoOnly` (no land priority). The refinement of the
model by the code is checked by the tests, not by TLC.

**The wait.** The call that waits is the kernel's own: a blocked
`flock(LOCK_EX)` is woken when the lock is released, by the holder's exit or
by its death (the kernel removes the locks of a process when its last
descriptor closes, SIGKILL included, `flock(2)`), and returns with the lock
taken. No event is waited for, so no wake can be missed. An earlier version
of this change waited on an inotify watch of the slots directory
(`IN_CLOSE_WRITE`) so as to wake on the release of any unit; the kernel sends
the close event before it removes the lock (`__fput` calls `fsnotify_close`,
then `locks_remove_file`), so a waiter could read the event, find the unit
still held, and wait again for an event that did not come, while it held
admission and the host waited behind it (the review of 2026-10-31). The
blocking flock has no such gap. So a holder does not unlock its units before
it closes them, which that review asked for while the wait read close events:
no gate waits on a close event now (nor did any gate on main), and an unlock
would add a step to the trace and to `formal/gate.tla` that changes nothing a
waiter sees.
`test_a_close_before_the_unlock_does_not_wake_the_waiter` shows a close event
with the lock still held leaving the waiter blocked, and
`test_a_waiter_woken_by_a_close_event_fails` shows the tests reject that wait.

A blocked flock waits on one lock, so the claim (`_Waits` in
`bazel_gate.py`) waits on each unit it found occupied in a thread of its own,
each with an open file description of its own (`flock(2)`: descriptors from
separate `open` calls "are treated independently"), and the claim's own
thread waits on a `threading.Condition` until a thread has its lock, then
takes that file. A release of any unit it waits on wakes the call on that
unit, so no unit stands idle while the claim waits. The threads block every
signal, so that a signal reaches the claim's thread (`signal(7)`: "A
process-directed signal may be delivered to any one of the threads that does
not currently have the signal blocked"), where Python runs its handler and
the handler's `AdmissionCancelled` interrupts the wait (`threading`, "Lock
acquisition can now be interrupted by signals on POSIX").

A thread blocked in flock cannot be stopped from Python: the call is retried
after a signal unless the handler raised (PEP 475), and handlers run in the
main thread only; a close of its descriptor does not wake it (the flock system
call holds the file until it returns, `fs/locks.c`). So the waits that lose
are not stopped. A thread whose call returns once the claim waits no more (it
has its weight, or it ended by an exception) lets go of the lock at once
(`flock(LOCK_UN)`, then the close) and ends: it holds the unit for those two
calls, and nothing of the claim. The threads that lost are blocked until their
unit is released, or the gate's process ends, which ends them (daemon
threads); with them blocked, the gate runs its client as before. A gate's
threads never wait on a unit its claim holds (`WaitsApartFromClaim`).
`test_waiters_that_lost_let_go_of_the_units_they_get` shows each wait that
lost letting go of the unit it got. A wait that lost may wake while the gate
exits, where Python ends a thread that takes the GIL back once the
interpreter finalizes, so it touches nothing the exit needs: its file is
unbuffered, the trace's lines are `os.write`s, and nothing it raises leaves
the thread (an exception would be printed on `sys.stderr`, and a thread inside
a standard stream's buffer at the exit aborts the interpreter).
`test_a_lost_wait_that_wakes_while_the_gate_exits_changes_nothing` has such a
wait get its unit during the exit, with its unlock raising: the gate exits 0
and writes nothing on stderr.

**What the order costs.** While the head waits, nothing behind it is
admitted, and the units it has taken stand idle until it has its weight: a
light behind a full head that holds one unit waits until a second comes free,
though it could run on the first. No free unit stands idle: the head waits on
every unit it found occupied, and the first one released is its own
(`NoUnitIdleWhileClaimWaits`, `gate_wait_any_test`). From 2026-10-31 to
2026-11-01 the head blocked on the first unit it found occupied alone, and a
unit released meanwhile stood idle until that one call returned: a light head
that found `unit-0` held by a long presubmit and the others by short builds
kept the lights behind it waiting for the presubmit
(`known_bug_gate_wait_on_first_test`). The simulation of 2026-11-01
(`docs/plan/notes/gate-wait-any-2026-11-01/`: four units, a light claim takes
one and a full one two, Poisson arrivals, lognormal durations) put the mean
wait of a light claim at one claim per six minutes at 29 minutes for the gate
before 2026-10-31 (no order), 233 for the wait on the first unit and 27 for
the wait on any release, with a full claim's longest wait 588, 465 and 111
minutes. A sample of the host's slots every 30 s for an hour of that day's
work (`gate_sample.py.txt` there, which reads `/proc/locks`) found a gate
waiting in 56 of 107 samples, and fewer than four units held while one waited
in 11 of them: a unit stood free while a claim waited about one time in five,
under the wait on the first unit.

**A gate under a held claim.** While a gate holds units, the clients it runs
(the Bazel client, and the coverage step's clients of a pre-merge command) have
`DCFS_GATE_CLAIM=<pid>:<starttime>` in their environment: the gate's pid and
field 22 of `/proc/PID/stat` (the kernel's
`Documentation/filesystems/proc.rst`, `start_time`: the start in clock ticks
since boot, read from the last `)` of the line because the name of the process
may hold spaces and parentheses). A gate that starts with it set refuses at
once:
"bazel_gate: refusing to start: a gate started under a held claim would wait
for units its own parent holds", naming the pid, `fail-no-answer.md` and
`parallelism-and-budget.md`, exit 1, no weight read, no handler, no claim, a
`refused` trace line. Such a gate would wait for admission behind the claim at
the head of the line, which waits for the units its own parent holds, and its
parent's client waits for it: no one of them ends (formal/README.md,
`known_bug_gate_nested_under_claim_test`; with the refusal,
`gate_nested_refused_test`). Before this change it deadlocked only when units
ran short; since the head keeps admission it does so as soon as any other
claim is at the head, so it is refused. It refuses only a marker that names a
process that exists with that pid **and** that start time: a dead holder, or a
live process that has the number now (pid reuse), is no holder, so a marker
left in the environment of a long-lived Bazel server never refuses a later
gate. A marker that is not `<digits>:<digits>` is no holder either. A stale or
malformed marker is written on the `begin` line (`marker`). A run's program
runs after the claim is let go (F237d) and has no marker, so a gate it starts
claims as any other (`test_run_program_has_no_marker_and_its_nested_gate_claims`).
No gate is started under a claim today: the tools that run Bazel through the
gate (`test_first_tool`, `merge_lane --check`, `sweeps`, the CI scripts) do
it from a `bazel run` program or from the shell; the coverage step's check
(`//tools/diff_coverage:check`) runs only git. The refusal makes any that
does so loud instead of silent. Even a gate that would claim nothing (a
`query`) is refused: the marker does not read its weight.

*The limit of the refusal.* It is only as good as the marker's way to the
nested gate, through the environment and the process table, and two things
break either. A client that clears its environment before it starts the gate
(`env -i`, a wrapper that rebuilds the environment from nothing, a `sudo` or a
`bwrap` that resets it) takes `DCFS_GATE_CLAIM` away, and a gate in a pid
namespace of its own (a sandbox that hides the host's processes) cannot find
the holder's `/proc/PID`. In both the gate goes on, waits for admission behind
the claim at the head of the line and, if that claim waits for the units the
client's own gate holds, never ends, with no message, as it did before the
marker. That the refusal is blind there is recorded, not closed:
`test_a_client_that_clears_its_environment_is_not_refused` starts the gate
under an empty environment and shows it waiting. A client that has to clear its
environment must keep `DCFS_GATE_CLAIM` (the allow-list of `env -i` and of
`sudo`'s `env_keep`), or start Bazel from the program of a `bazel run`, which
holds no claim.

**Lanes still on an older gate.** Each lane runs the `bazel_gate.py` of its own
checkout, and the units and `admission` are shared by all of them. A lane on
the gate of before 2026-10-31 lets go of admission to wait, so it is no head of
the line: it can overtake a waiter of this gate, and while it waits for a unit
it takes the unit with a blocking flock and lets it go again (`LOCK_UN`), so
the unit it held is free at once and the line is as unfair as it was. A holder
of an older gate sets no marker, so a gate its client starts is not refused
either. The order and the refusal hold between gates of this version only: a
measurement of the wait before and after needs every lane rebased onto the
change (or its gate restarted), and one taken before is not a measurement of
it.

The gate remains the client's parent and owns the locks until the client
exits, except for the program of `bazel run` (below). Python's non-inheritable
`open` descriptors and
[`Popen(close_fds=True)`](https://docs.python.org/3/library/subprocess.html#subprocess.Popen)
keep locks out of the client and all servers or `bazel run` descendants.
Unlike inheritable descriptors plus exec, an idle daemon cannot extend a
claim. Forced `--batch` is no longer needed or inserted.
An explicitly requested `--batch` is still the caller's responsibility.
The gate waits for the client, not daemon descendants.

**`bazel run`:** the claim covers the build, not the program (F237d). The
gate adds `--script_path` to a `run` (one that names its own is left alone),
so the client builds under the claim and writes a script instead of running
the program; the gate lets go of the claim, then runs the script, which
`exec`s the program with the arguments after `--` and the gate's stdin. A
program that runs Bazel through the gate again (`merge_lane --check` and
`tools/test_first_tool`, below) is then a nested gate that
claims while its parent holds nothing; a claim held through the program
deadlocked two such parents (`formal/README.md`, "The gate model":
`gate_hold_through_program`; `gate_nested_test`). This is what `bazel help run` advises: "If your script
needs stdin or execution not constrained by the bazel lock, use 'bazel run
--script_path' to write a script and then execute it." The program's work
is therefore not charged against the budget, which was already so for what
it starts outside Bazel's scheduler (above). A failed build runs no program
and returns the client's status. A signal in the program's phase is
forwarded to the program as it is to the client. The program is the build's
next client, so F311's rule holds for it (below): `child` is reset and
`launching` set before the claim is let go, so a signal that comes from
there until the program is bound waits in `pending` and is sent to it, as for
a client that starts; one that comes in the few instructions between the
build's `child.wait()` returning and that reset is lost, as after any client
(below), and the program runs; one after the program's `wait` returned is
swallowed and the gate returns the program's status
(`test_signal_while_the_program_starts_is_queued_for_it`,
`test_signal_before_the_claim_of_a_run_is_let_go_is_queued_for_it`,
`test_signal_after_a_wait_of_a_run_is_lost_and_status_is_the_programs`).

The pre-merge command is a `test`, so it has no script and no program. The
`bazel run //tools/diff_coverage:check` of its coverage step is not run this
way either: `spawn` starts it as a client under the pre-merge claim, with no
`--script_path`, because the step reads its output and the check starts no
Bazel (a signal reaches it, as it reaches the other coverage clients:
`test_the_checks_run_is_a_client_of_the_claim_not_a_script`,
`test_a_signal_while_the_checks_run_client_runs_reaches_it`). The same check
run by a person through the gate is a `bazel run` like any other.

**Every Bazel client goes through the gate.** Since the claim of a run does
not cover its program, a program's own Bazel calls are charged only if they
go through the gate again, as a nested gate under a run that holds nothing
(`formal/README.md`, "The gate model": `gate_nested_gated_test`). The clients
of the repository that did not are routed: `tools/test_first_tool` runs
`python3 -I GATE bazel test ...` with the `--bazel_gate` that `bazel run`
passes (this directory's `bazel_gate.py` and `premerge.py`, as data of the
tool: the gate of the checkout the tool was built in, which is main's own in
the F218 gate checkout); `.github/ci/test.sh`, `coverage.sh`, `noisy.sh`,
`osv.sh` and `profile.sh`, the steps of `.github/workflows/ci.yml` and
`mutation.yml`, `tools/reproducible_build.sh` and `tools/style_check.py` run
`python3 -I tools/agents/bazel_gate.py bazel ...`; `sweeps.py` does the same
for its `info` and `shutdown` (unmetered, whatever workspace the server
serves), and `tools/mutation/mutate.py` runs its `--bazel` program through its
`--gate` (the real workspace's, not the scratch copy's, which a mutant may
change). `foreman.py` and the C++ foreman run the history check's
`bazel run //tools:test_first_tool` in the F218 gate checkout through the gate
that checkout holds
(`python3 -I tools/agents/bazel_gate.py`, relative to it: main's copy, like
the other checkers). On a CI runner the gate is on too: a command that takes
units makes `/tmp/opencode/dcfs-bazel-slots` on demand (`_claim`; `query`,
`cquery` and `shutdown` take none and make nothing), nothing needs `/dev/kvm`,
and the only requirement is `python3`, one of `prepare.sh`'s
`HOST_PACKAGES`. `test.sh` runs its `query`, `cquery` and
`test` in turn through one gate each, holding no claim between them (the
model's `gate_wrapper_test`).
`tools/repo_shape.py` checks it (`bazel_through_the_gate`,
[the rule](/docs/rules/process/parallelism-and-budget.md)): a script or tool
of `tools/`, `.github/`, `test/` or `bench/` that runs `bazel` or `bazelisk`
at the command position of a shell or workflow line, or as the first element
of a Python or C++ argv, other than through the gate, is reported with its
file and line, unless `tools/repo_shape_bazel_clients.txt` lists the file
with a reason. A test file is not read, nor a program held in a variable
whose name has no `bazel` in it, a multi-line list whose first line ends at
the opening bracket, or a command built from a string. The list only shrinks.
It names the gate itself and the Bash hook (which rewrites a parsed command
line and runs nothing): nothing else.

SIGINT, SIGTERM, SIGHUP and SIGQUIT sent to the gate are forwarded to the
client; terminal process-group signals also reach the client directly.
Consequently Ctrl-C can deliver SIGINT twice, directly and via forwarding;
the gate does not distinguish terminal-group signals from targeted signals.
The gate retains locks while waiting for client exit, returns normal exit
codes unchanged and maps signal termination to `128 + signal`, following
[Bash's exit-status convention](
https://www.gnu.org/software/bash/manual/html_node/Exit-Status.html).
Handlers are installed before admission. A signal during an admission or
unit wait cancels that wait and returns `128 + signal` without starting a
client or printing a traceback; closing the lock descriptors releases any
partial claim, as `flock(2)` releases a lock on the last close. Once
spawning begins, signals are queued until spawn ends and then forwarded.
Handlers are restored after execution; an unknown native handler (`None` in
Python) restores to `SIG_DFL`, as Python cannot reinstall that unknown
handler. A signal that arrives after the last client's `child.wait()`
returns (a run's program: its `wait`) and before the handlers are restored is
forwarded to a client that has already exited, and
[`Popen.send_signal`](
https://docs.python.org/3/library/subprocess.html#subprocess.Popen.send_signal)
does nothing for a process that has completed: the signal is swallowed, and
the gate returns the client's own status, not `128 + signal`. The window
covers the release of the claim, which happens in the middle of it (a run's
claim is let go before its program, so for a run the window of the build's
client is the few instructions before the program is awaited). The
model checks that a signal is lost only then
(`NoSignalLostWhileClientRuns`, `formal/README.md`, "The gate model"), and
`test_signal_after_wait_returns_is_lost_and_status_is_the_clients` pins it. A
run can have a client after the first: the pre-merge command runs the presubmit
run, then the coverage step's `bazel build`, `info`, `coverage` and `run` of the
check, one after the other under the one claim. While the first has exited with
status 0 and its record is written, the gate cannot know which client is the
last, so from the exit of the first until the coverage step returns a signal
that comes while no client runs cancels the gate as one before the first client
does: it returns `128 + signal`, and no further client starts (the model's
`NoSignalDroppedBeforeNextClient`, `formal/gate.tla`; `GateCoverageTest` in
`premerge_test.py` pins it). Each write of the record is whole or not at all
(`premerge.write_record`); a cancel between the two writes of the presubmit
record, or after a coverage part was begun, leaves one without its marker, which
`merge_lane` refuses, as for a killed run. A signal while one of those clients
starts waits in `pending` and goes to it, as for the first. The trace spec of
the committed model (`GateTrace.tla`) does not explain a signal in this part of
a run (`cancel`, `queued` or `forwarded` after the presubmit client's `reaped`
line, whose coverage clients write no lines of their own):
`//formal:trace_gate_test` does not run the path. The model has the property
(`formal/README.md`, "The gate model"). The paragraph above is the case of every
other run: a run that is not pre-merge, one whose first client failed or wrote
no record, and the signal after the coverage step returned. These guarantees
start at admission, after any preliminary classification query. Forwarding is to
the client (a run's program, once it runs), relying on Bazel to manage its own
run children, not to a new session that would change terminal/job-control
behaviour.

**SIGKILL tradeoff:** killing the gate closes its locks immediately but can
leave its client and run children executing unclaimed. This is accepted;
do not use SIGKILL as normal cancellation. Linux `PR_SET_PDEATHSIG` could
kill the immediate client, but adds a pre-exec parent-death race and does not
cover all run descendants or idle servers. It cannot make whole-tree exit
and lock release atomic. No claim survives merely because a daemon does.
Spawn failure and normal client exit also release all locks.
**Never unlink or replace lock
files or clean this directory while invocations may exist.** Empty files
are not stale reservations and need no cleanup.

Prior art: Linux [flock(2)](https://man7.org/linux/man-pages/man2/flock.2.html)
and Python [fcntl.flock](https://docs.python.org/3/library/fcntl.html#fcntl.flock),
read before implementation; unlike a PID ledger or process-shared counter,
the kernel owns cleanup after SIGKILL. The repository already uses flock
for meter readers. A service or System V semaphore would add lifecycle or
undo bookkeeping this file-descriptor primitive does not need. Query syntax
is from the [Bazel query language](https://bazel.build/query/language#attr).
Tests: `//tools/agents:bazel_gate_test`, with real locks, separate processes,
pipe rendezvous and daemon/SIGKILL coverage; no timing-based assertions.
`WaiterMutantsTest` runs the tests of the wait against copies of the gate with
a waiter that misses a release (a wait on a descriptor that gets no release),
one that lets go of the unit it woke for, and one that lets go of admission,
and requires each to fail the test written for it, with the unchanged gate
passing the same tests.
The gate is modelled in `formal/gate.tla` (no unit leaked or held twice, no
waiter holding admission, no deadlock, a claim released when its gate dies),
and `//formal:trace_gate_test` runs these tests with the gate's trace on
(`DCFS_BAZEL_GATE_TRACE`, a file the gate appends one JSON line per step to)
and checks each test's trace against the model: `formal/README.md`, "The gate
model" and "Trace validation of the gate".

PSI admission and splitting the machine-load/quota rule remain F180 follow-up
work, not part of this wrapper.

## bash_guard

The hook also returns the matching section of
`docs/rules/checklist-orchestrator.md` as nonblocking context: foreman
dispatches and `opencode run --session` messages select `before-dispatch`,
merge_lane selects `before-merge`, and kill/pkill selects `before-stop`.
This uses stdout JSON with `hookSpecificOutput.hookEventName: PreToolUse`
and `additionalContext`, without a permission decision, per Claude Code's
[PreToolUse decision control](https://code.claude.com/docs/en/hooks#pretooluse-decision-control)
(read 2026-10-25). Existing refusals still exit 2; reminders never grant
permission or introduce a refusal. Unrelated commands remain silent.
The checklist parser does not inspect shell strings, substitutions or
here-documents.

A PreToolUse hook on Bash and Monitor (step 25.67, with 25.45 item 6;
Monitor runs a shell command too, so the matcher names both) that refuses the
commands the process rules forbid, before they run. Claude Code passes the
tool call as JSON on stdin (`tool_name`, `tool_input.command`, `cwd`, which
follows the shell's `cd`, and `agent_id` inside a subagent); a refusal is exit
code 2 with the reasons on stderr, which Claude Code shows the agent; anything
else exits 0, except a malformed input or a failure of the guard itself,
which exit 2 (F813, below). Each message names the rule's anchor and gives
the one-line fix.

| Refused | Rule |
|---|---|
| heavy `bazel` or `bazelisk` invocation without `python3 -I tools/agents/bazel_gate.py` | F180, [`rule-parallelism-and-budget`](/docs/rules/process/parallelism-and-budget.md) |
| `pkill -f` / `pgrep -f` whose pattern matches the command text (the shell's own command line) | [`rule-no-pkill-self`](/docs/rules/agents/no-pkill-self.md) |
| a `bazel` command in the main checkout, run by a lane agent (a session whose project directory is a lane, or any subagent) | [`rule-cd-into-lane`](/docs/rules/agents/cd-into-lane.md) |
| `bazel run` with `--config=fast` before `--` | [`rule-no-bazel-run-fast`](/docs/rules/process/no-bazel-run-fast.md) |
| `git reset --hard` where `git status` shows changes to tracked files, unless an earlier `git commit`, `stash` or the like in the command may clean the tree | [`rule-no-reset-hard-dirty`](/docs/rules/process/no-reset-hard-dirty.md) |
| `bazel ... \| tail`, `\| head` or `\| grep` when an `&&` follows it, unless `set -o pipefail` came first | [`rule-no-pipe-bazel`](/docs/rules/process/no-pipe-bazel.md) |
| a test run outside Bazel: `python3 x_test.py` (any python, options, `time`/`nohup`/`env`, pipelines, `sh -c` scripts), `bash x_test.sh`, `./x_test.py`, a test binary (`./bazel-bin/.../x_test`), `pytest`, `python3 -m unittest`/`-m pytest`/`-m ..._test`; not reading, editing or committing a test file, `bazel`, or a script not named `*_test` | [`rule-no-direct-test-run`](/docs/rules/process/no-direct-test-run.md) |
| `kill`, `pkill` or `killall` of a process that is not yours: its working directory is not under your lane (or its `.gate` tree) and it was not started by your agent (the nearest agent CLI above the hook, or a descendant of it); the refusal names the owner's lane. `kill $VAR`, process groups and `pkill` selectors other than a name (`-u`, `-P`, `-t` ...) cannot be checked and are refused; so is a `/proc` entry that cannot be read. An orphan (its owner provably gone: session leader dead or reparented to init or a subreaper, no live agent above it, in its session or with its lane as directory, same user) may be killed, and the hook says which case applied | [`rule-kill-only-your-own`](/docs/rules/process/kill-only-your-own.md) |

It parses with `shlex` and allows what it cannot parse (an unbalanced quote, a
here-document, a `cd` into a variable, an invalid regex; a `kill`, `pkill` or
`killall` with a pattern it cannot read is refused instead). It looks inside
the script of `sh -c`/`bash -c`/`zsh -c`/`dash -c` and `eval` for
`rule-no-direct-test-run` and `rule-kill-only-your-own`, not inside
`python -c` code or here-documents.
A hook input it cannot read (not JSON, nested or large beyond what it can
hold, not an object), one with no `tool_name` string (the hook is registered
for Bash and Monitor only, so the key was renamed), a Bash or Monitor call
with no command string (a Monitor WebSocket watch, which has `ws` instead of
`command`, runs no shell and is allowed), or an exception of its own, is
refused with a message naming the cause (F813): the harness's contract
changed or the guard broke, and an allow would leave every rule off
silently. A failed import of `bazel_gate` or of a module it imports
(`gate_queue`, `premerge`; an exception or a `SystemExit` at import, as a
dirty main checkout can cause since the hook runs its copy) is caught: every
rule that needs no import stays in force, an unwrapped Bazel command is
refused naming the failure (the stand-in has no free command, so
`bazel shutdown` too), and a wrapped one is judged by the other rules only,
since `bazel_gate.py` cannot start when its imports fail (F1132). What the
program cannot report itself (a failed import of `bash_guard.py` itself,
`python3` not starting, the timeout) is blocked by `"onFailure": "block"` in
the hook entry (Claude Code 2.1.295 and later; the
hooks reference, "Block the action when a hook fails"). Polling loops and
Docker without `sg docker` are not
refused (russ, 2026-10-20). Registered in the checked-in
`.claude/settings.json`, which runs the main checkout's copy from every lane
(`${CLAUDE_PROJECT_DIR%%/lanes/*}`; russ, 2026-11-19: "Go ahead and make the
change yourself"). So a lane's edit to `bash_guard.py` takes effect only after
it lands, and a broken `bash_guard.py` on main refuses the guarded calls in
every lane:

Wrapped Bazel commands still get the existing lane, run-fast and pipeline
checks. Mentioning the wrapper in an `echo` does not authorize another
command; query-only invocations do not require the wrapper.

```json
{"hooks": {"PreToolUse": [{"matcher": "Bash|Monitor", "hooks": [{"type": "command", "command": "python3 -I \"${CLAUDE_PROJECT_DIR%%/lanes/*}\"/tools/agents/bash_guard.py", "timeout": 10, "onFailure": "block"}]}]}}
```

Tests: `//tools/agents:bash_guard_test`.

## test_first_tool

Checks one slice of a step branch for test-first evidence (plan step 25.52).
It lives in `//tools` (C++, `tools/test_first.h`) and is listed here because the
orchestrator runs it at merge, like the other tools in this file. Run it from
the lane that holds the branch; the work tree must be clean:

```bash
bazel run //tools:test_first_tool -- --first=REV --last=REV \
    [--bazel_flag=FLAG[,FLAG...]] [--workspace=DIR]
```

`bazel run` takes no `--config=fast` here (it is not defined for `run`); pass
it to the inner `bazel test` with `--bazel_flag=--config=fast`.

- `--first=REV`: the slice's first commit, the one that adds or changes only
  tests, with their evidence (below). `--last=REV`: the slice's last commit.
  Both are explicit because the implementer's slice report already names them.
- `--bazel_flag=FLAG[,FLAG...]`: added to `bazel test`, e.g.
  `--bazel_flag=--config=fast`. It is one comma-separated list, not repeatable
  (the last occurrence wins), so a flag value cannot contain a comma.
- `--workspace=DIR`: the checkout; default `$BUILD_WORKSPACE_DIRECTORY`, which
  `bazel run` sets.
- `--bazel_gate=FILE`: this directory's `bazel_gate.py`, which runs the tool's
  `bazel test` (`python3 -I FILE bazel test ...`, "bazel_gate" above); the
  `bazel run` passes it. A tool with none, or with one that does not exist, has
  no verdict (exit 2), and so has one whose gate cannot run Bazel (output that
  starts `bazel_gate: ` with exit 1, which is also Bazel's code for a failed
  build).

What it does:

1. Refuses a dirty tree and a first commit that is not an ancestor of the last.
2. Lists the files of the first commit. Each must be a test file, one table in
   `tools/test_first.cc`: `*_test.cc`, `*_test.py`, `*_test.sh`, `*_test.bzl`
   (Starlark tests), `testdata/`
   and `testonly/` directories, the `test/`, `formal/known_bugs/` and
   `formal/limitations/` trees, and `BUILD.bazel`. Two kinds of file that
   are no test files may ride with them, since neither changes behaviour
   (row F1381): a file of `docs/plan/notes/NAME/captures/` that the commit
   adds or changes and whose header has a field `exit: N` with N not 0,
   before the line `---` that ends the header; and the row
   `docs/plan/followups/F<n>.tsv` when the commit's subject names it as
   its owner: `F<n>: ` at its start, or right after `plan: `, `process: `,
   `notes: ` or `agents: `. A capture that records no failure, a file outside
   such a directory, another row and a deleted capture or row are refused
   like any other file. A touched `BUILD.bazel` is
   read as rules (by the pinned buildozer, at the commit and at its parent):
   every new, changed or removed rule must be a
   `*_test`, a `test_suite`, `testonly` or generated by a test, except that a
   `filegroup` whose `srcs` differ only by test files (same kind, visibility
   unchanged) is allowed; a rule that was production may not become
   `testonly`, and no visibility may change.

   The rules are those buildozer can name. It reads syntax and evaluates
   nothing, and its `print label` prints nothing for a call whose `name` is
   no string literal. That covers every call of a list comprehension, the
   shape of `formal/BUILD.bazel`'s generated tests
   (`[tla_trace_log_test(name = "trace_%s_test" % test, ...) for ...]`), and
   a call in a `for` block. It labels a rule named after its package by the
   package alone (`//p`), and gives that implicit name to the one unnamed call
   of a file. buildozer's `print kind startline endline` lists every call, so
   the calls that are no named rule are known. Those of `package`,
   `exports_files`, `glob` and `select` make no rules and are left out. Which
   rules the other calls make is unknown, so if a BUILD file has any of them
   at the parent or at the commit, and the commit changes a line of code
   outside its named rules (a new or removed comprehension, an entry of the
   dict it iterates, a line of its call, an assignment, a load) or on a line
   a named rule shares with such a call, the tool
   gives no verdict (exit 2), with a message that names
   `docs/rules/process/fail-no-answer.md`, the calls and the lines. A pass
   would judge the slice without those rules: they might be tests that never
   ran, or production rules. A hunk header of `git diff` that the tool cannot
   read is no verdict as well, since that hunk's lines are unknown. The shape
   with a verdict is a new test written as a call at the top level with a
   literal name (and literal file attributes), and nothing else of such a
   file changed in the first commit.
   Sources: the buildozer README at v10.1.0 ("Buildozer works at the
   syntax-level. It doesn't evaluate the BUILD files"; `print` and its
   special attributes), its `cmdPrint` (`label` prints nothing when the rule
   has no name) and `File.Rules`, which walks into comprehensions and `for`
   blocks (`edit/buildozer.go`, `build/rule.go`, `build/walk.go`), and
   `//tools:test_first_buildozer_test`, which runs the pinned binary on each
   shape.
3. Finds the test targets that own those files and runs them at the first
   commit, expecting failure, and at the last, expecting a pass. The tool runs
   no `bazel query` of its own (F200: the graph is Bazel's cached build
   output, not a lock workaround, see `tools/test_graph.h`): `bazel run`
   passes it two genquery outputs,
   `//tools:test_graph` (the repository rules the tests reach, with their
   `srcs` and inputs) and
   `//tools:test_list` (the test targets), as `--test_graph` and `--test_list`.
   Owners are test rules of any kind (not only cc, py and sh): the
   tests that read a changed file (it is among their inputs, directly or
   through other rules, as `tests ^ rdeps` would say). A `.bzl` file is no
   target, so the owners of a changed `.bzl` test file are every test of every
   package whose BUILD file loads it, directly or through another `.bzl` (read
   from the `load` statements at the commit). The first commit's BUILD files are
   read with the pinned buildozer (`--buildozer`). A test the first commit adds
   is not in the graph (at merge it is main's), so a new `*_test` rule of
   those files owns a changed file that one of its file attributes names:
   `srcs`, `data`, `config` and `spec` (`tlc_test`), or `log`
   (`tla_trace_log_test`). Another attribute, such as `args`, credits
   nothing.
   A target that passes at the first commit is listed (`passed at first`) and
   rejects the slice only if a changed file is in that test's own `srcs` (a
   file it only reads as `data`, as a lint test reads every `tools/` source,
   does not count; the test's `_bin` beside it does), or if nothing failed at
   all.

   An owner that is incompatible with the configuration the tool runs under (a
   `target_compatible_with` the host does not satisfy, such as
   `//dcfs:asan_runtime_test`, which needs `--config=asan`) is skipped: the
   report lists it (`skipped (incompatible): TARGET`), it counts as neither
   passed nor failed, and the slice is judged by the owners that ran, which are
   the only ones run at the last commit. A slice whose every owner is skipped is
   rejected with a reason naming them ("nothing was shown to fail"); pass the
   configuration they need with `--bazel_flag` to run them. Source: Bazel's
   platforms documentation, "Skipping incompatible targets"
   (https://bazel.build/extending/platforms): an explicitly requested
   incompatible target is an error ("Target //:t is incompatible and cannot
   be built, but was explicitly requested."), and
   `--skip_incompatible_explicit_targets` (listed by `bazel help test`) skips
   it "silently". The tool does not pass that flag, because a silent skip
   names nothing, and a target missing from the summary could as well have
   failed to analyze. It reads Bazel's notice for each owner instead; an
   `ERROR:` of another reason in the same run stays, and
   with it the failure.

   A slice that changes a `.bzl` test file (a deleted one is refused: "deleting
   a Starlark test file is no tests-first slice") is held to more, since every
   test of the loading packages is an owner (orchestrator's ruling, 25.83
   round 3, H1):
   - (a) A target is the slice's own only if its own BUILD statement changed:
     in a package that loads the `.bzl` and whose BUILD file the first commit
     changed, a statement that a hunk of `git diff -U0` lies in and that made a
     rule new or different from the parent's text. The rules, and the lines
     each statement fills (its call line to its closing `)`), are what the
     pinned buildozer prints for the BUILD file at each commit
     (`print kind label startline endline attrs`): it reads the file as syntax,
     so indentation and the lines after a statement never lengthen it. A hunk
     counts only if it adds or removes a line of code inside a statement,
     judged line by line (a hunk that changes a comment there and adds code
     elsewhere does not count), so a comment, a blank line, an assignment or a
     deletion between two rules (outside any statement), an edit after the
     last rule, and a comment inside a statement credit none. A removed line
     of code counts where the hunk's added lines stand, or, for a pure
     deletion, between the lines on both sides of it. A call in a top-level
     `for` block or a list comprehension is not listed among the rules, so it
     is credited nothing (and a change to it is no verdict, above); one with
     a literal name inside an `if` block is listed but cannot be printed,
     which is no verdict. All the rules of a touched statement are the
     slice's. A rule whose text changed
     only through a macro's `.bzl`, with no such hunk in its statement, is
     not.
   - (b) It must fail with a test failure: the summary line `FAILED in`. A
     target that failed to build, timed out or has no status is not credited.
     If none of the slice's targets fails the slice is refused with "no test
     the slice adds fails at the first commit"; a failure of any other test
     that loads the file does not count.
   - (c) Every one of the slice's targets must fail: one that passes at the
     first commit refuses the slice, named in the reason, even when another
     fails; so does one that timed out, failed to build, has no status or was
     not run ("did not fail at the first commit").
   - H1 credits a target, not a case; a case added to a target whose BUILD
     statement is unchanged is not seen.
4. A build failure at the first commit counts as failing and is labelled
   `build failed`, with its first five `ERROR:` lines; the reviewer confirms
   they name a symbol or target the code commit adds. It is refused when no
   `ERROR:` line names a test file or a test of the slice (for a Starlark test
   file, the slice's own targets by (a), not every test of the loading
   packages). A name counts only whole on its right and as a suffix on its
   left: `//dcfs:foo` is not in `//dcfs:foo_bar` or `//dcfs:foo/bar`, and
   `dcfs/foo_test.cc` is in `x/dcfs/foo_test.cc` (an absolute path) but not in
   `dcfs/foo_test.cc.orig`.
5. Checks the starting branch out again, also when Bazel breaks.

The report (stdout) is what the merge record quotes: `ACCEPTED` or `REJECTED`,
the targets, the failing test names at the first commit (one `failing:` line
each) and the reasons for a rejection. Exit code 0 is accepted and 3 rejected.
Any other code means no verdict: 2 when the check could not be made or the
usage is wrong, and 1 for a flag Abseil does not know.

## diff_coverage_check

Checks that every line and branch a range of commits adds or touches is covered
by a test, or listed in `docs/coverage.md` with its reason (plan step 25.39a;
AGENTS.md: new code arrives fully covered). The coverage gate checks only that
the total does not fall below the baseline. It is one command in
`//tools/diff_coverage` (Python, reusing the lcov parser of
`tools/coverage_diff.py`) and is listed here because the orchestrator runs it
at merge, beside `test_first_tool`:

```bash
cd ~/Sources/dircachefs/lanes/lane-N
bazel run //tools/diff_coverage:check -- --base=FIRST^ [--lcov=PATH]
```

- **It writes nothing into the source tree**. It used to take a report
  and a diff from a gitignored directory inside the tree, through two label
  flags, and a session that may not write there could not run it; a check that
  writes into the tree it produces evidence for also leaves that tree
  different. Now it makes the diff itself (the `git diff` that
  `DIFF_COMMAND` in `diff_coverage_run.py` holds, with Git's myers algorithm
  whatever the user's `diff.algorithm` says, read from a pipe), reads the
  report where it is, and cuts the report with `.github/ci/filter_lcov.sh`
  through a pipe (a report that is already cut is unchanged). The tree can be
  read-only. `ci-coverage/` in CI is written by `.github/ci/coverage.sh`, the
  coverage step, not by this command, which only reads it.
- `FIRST` is the slice's (or the step branch's) first commit; `FIRST^` is the
  base, so the first commit's tests are in the diff. `--head=REV` (default
  `HEAD`) ends the range. The workspace is `BUILD_WORKSPACE_DIRECTORY`, which
  `bazel run` sets; a relative `--lcov` is relative to where `bazel run` was
  run.
- The lcov is Bazel's combined report. Without `--lcov` it is
  `bazel-out/_coverage/_coverage_report.dat`: the report of the last
  `bazel coverage` run, read through the `bazel-out` symlink (the output path
  holds `_coverage/`). With it, any report, the raw one or the one CI publishes
  (`ci-coverage/coverage.lcov`: `SF`, `DA` and `BRDA` records of `dcfs/`,
  `bench/` and `tools/`); it must have been made at `HEAD`: the line numbers of
  the diff are the line numbers of the report. Take it from the CI run of the
  pushed commit (artifact `coverage-lcov`) or make it by running
  `.github/ci/coverage.sh --config=presubmit`: 40:50 with the test cache off
  and the build cache warm, 12 s when nothing changed (F277c cost note). A
  lane does not make it: the pre-merge record runs the check on the affected
  tests ("The diff-coverage part").
- Why it is not a Bazel test any more: a test's inputs are declared files, and
  the only way to hand it a report and a diff the commands made was a
  directory in the tree. The verdict is a function of the report, the range and
  `docs/coverage.md` all the same; what the cache gave (a rerun on the same
  three comes from it) costs seconds here.
- What it names: `dcfs/a.cc:12: branch 0.1 was never taken: <line text>` for a
  branch of a changed line, `dcfs/a.cc:11: line has no hit: <text>` for a
  changed line, and `dcfs/b.cc: no coverage record` for a changed non-test
  `.cc` (under `dcfs/`, `bench/` or `tools/`: a `tools/` or `bench/` one passed
  unnamed until F277c) that no instrumented binary links. A changed line with
  no DA record is not executable and is not checked; a line the change did not
  touch is not named however uncovered. Checked: `.cc` and `.h` files under
  `dcfs/`, `bench/` and `tools/`. Exit 0 when nothing is uncovered, 1 when
  something is, 2 when there is no verdict (no workspace, no report, git
  failed, a table row without a reason, a missing section, a file name git
  quoted).
- Exemptions are the table under `## Exempt changed lines` in
  `docs/coverage.md`: file, a substring of the line's text, a reason.
- Self-checks: `//tools/diff_coverage:diff_coverage_test` (an lcov file and
  diffs: an uncovered new branch, line and block refused; a covered change, a
  listed line, a deletion and an untouched uncovered line accepted),
  `//tools/diff_coverage:diff_coverage_run_test` (the command over repositories
  made in a temporary directory: the same verdict as the two-input form on the
  same range, the empty range, the tree byte-identical, a read-only
  checkout) and `//tools/diff_coverage:no_input_dir_test` (nothing names the
  old directory). `bazel test //tools/...` runs them; the empty range is the
  check on an empty diff.
- CI: the `coverage` job runs it on the report it just made, over
  `github.event.before..HEAD` (pushes) or the pull request's base and the
  merge commit (`//tools:ci_diff_coverage_test` pins the call).

## gated_files_tool

Checks a range of commits for changes to the files only russ may change (plan
step 25.62, `docs/plan/process.md` 4c, `rule-russ-gated-files`). It lives in
`//tools` (C++, `tools/gated_files.h`) and is listed here because the
orchestrator runs it at merge, beside `test_first_tool`:

```bash
bazel run //tools:gated_files_tool -- --first=REV --last=REV [--workspace=DIR]
```

- `--first=REV`: the first commit of the range, included. `--last=REV`: the
  last. Run it over the whole branch (`--first` is the branch's first commit),
  since an approval may be in a later commit than the change. `--workspace=DIR`:
  the checkout; default `$BUILD_WORKSPACE_DIRECTORY`, which `bazel run` sets.
  The work tree may be dirty: the tool only reads commits.
- The gated files are the lines of `tools/gated_files.txt` (`path | rule`, `#`
  comments), read at `--last`, and the list itself, which is gated whatever it
  lists. A list that is missing there or has a line without a rule, or a path
  twice, is no verdict.
- A file counts as changed when any commit of the range (the first included;
  a merge commit against each parent) adds, modifies or deletes it. A rename
  is a deletion and an addition.
- The approval is a line in the message of any commit of the range, starting at
  the first column:

  ```
  Russ-approved: tools/approved_macros.txt (russ, 2026-10-19: "ok")
  ```

  the path, then `(russ, `, a date `YYYY-MM-DD`, `: "`, his words and `")` at
  the end of the line; one line per file; the words are not empty and may hold
  quotes and parentheses. A line that starts with `Russ-approved: ` and is not
  of this form (another approver, no quote, a bad date, extra text) is
  reported whole as malformed and refuses the range, so a typo is not skipped.
  A line for a file the range does not change is ignored.
- The tool cannot tell his words from invented ones. The orchestrator asks russ
  and copies what he wrote; it never writes the line before he answers, and
  workers and subagents never write one (`rule-russ-gated-files`).
- `dcfs/coverage_baseline.txt` is not gated but checked (plan step F242,
  `rule-coverage-baseline`). When any commit of the range changes it, the tool
  reads it at the first commit's parent and at `--last` (`lines 97.27` and
  `branches 83.97`, once each, two decimals) and refuses the range if a value
  is lower, or if no coverage run whose values equal every value that changed
  is cited by a line of any commit message of the range, at the first column:

  ```
  Coverage-run: lines 97.31 branches 84.05 (CI run 18342)
  ```

  the values the coverage gate printed (rounded to two decimals, as its note
  names them), then where the run is in parentheses. One run must have the new
  value of every value that changed; an unchanged value needs none. A line that
  starts with `Coverage-run:` and is not of this form is reported whole as
  malformed and refuses the range. A baseline that cannot be read at `--last`
  or is not of the form is a refusal; one that cannot be read before the range
  is no verdict. The tool cannot tell a run that happened from one that did not:
  a baseline above what CI measures fails the coverage gate.

The report (stdout) is what the merge record quotes: `ACCEPTED` or `REFUSED`,
the range, one `approved:` line per gated file the range changes (the quoted
words and the commit that carries them), a `coverage-baseline:` line for a
baseline that rose (the old and new values, the cited run and the commit that
cites it) and one `refused:` line per reason (each file without a line, naming
the commit that changed it; each lowered or unmeasured baseline value; each
malformed line). Exit code 0 is accepted and 3 refused. Any other code means
no verdict: 2 when the check could not be made or the usage is wrong (not an
ancestor, a bad revision, an unreadable list), and 1 for a flag Abseil does not
know.

The tests are `//tools:gated_files_test`: the unit tests over a scripted git,
and its self-check, the histories in `tools/testdata/gated_files/` (one
`.history` file each: `expect: refused` or `accepted`, the commits with their
files and messages, the list, optionally `range:`, and `before:` and `after:`
lines for the text of the coverage baseline), which the tool must refuse
(a change without a line, a line for another file, a malformed line, a line
outside the range, an edit of the list, a deletion, a lowered baseline, a raise
with no cited run) or accept.
