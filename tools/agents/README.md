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
`bazel_gate.py` as a process with a fake `bazel`), `merge_lane_test.py` (`PremergeTest`: one refusal
per shape, with its message and its trace event) and `premerge_set_test.py`
(the set, and the affected tests over the real graph).

## bazel_gate

The Bazel wrapper. It checks disk space, supervises the client, and records
the pre-merge run. It admits nothing, queues nothing and limits nothing (russ,
2026-12-19, on the admission queue that was here: "I agree with your
recommendation. Delete the queue."; on its caps: "Delete the caps"). What
holds a machine's load is Bazel's own limits and the remote executors
([rule](/docs/rules/process/parallelism-and-budget.md)).

Invoke it directly, not through `bazel run`:

```bash
python3 -I tools/agents/bazel_gate.py test --config=fast //tools/...
python3 -I tools/agents/bazel_gate.py bazel build //dcfs:dcfs
python3 -I tools/agents/bazel_gate.py bazelisk test //tools/agents/...
```

What `main` does, in order:

1. It refuses (exit 1, naming the file) to run a `bazel` that is a wrapper of
   itself: the file that exec would find (`shutil.which` over `PATH`) is a
   script, with a `#!` line, whose text names `bazel_gate`. A shim named
   `bazel` first on `PATH` that runs the gate once made the gate's own
   `os.execvp("bazel")` find the shim again, and two processes exec'd each
   other for hours with no Bazel started (F277c). Name the real Bazel by path
   (`python3 -I tools/agents/bazel_gate.py /usr/bin/bazel ...`) or put it first
   on `PATH`.
2. It refuses (exit 1) any command that may run an action while the
   filesystem of `~/.cache/bazel` (or of the image behind it, on a loop
   device) has under 14 GiB or 5% of its inodes free (F1109: a cold lane
   costs 9.1 GiB, and a full disk failed every run with ENOSPC). The message
   says what to do: stop, and tell Main. "May run an action" is every command
   not in `NO_ACTION` (`query`, `cquery`, `aquery`, `info`, `shutdown`,
   `version`, `help`, `license`, `clean`, `dump`, `canonicalize-flags`, `mod`,
   `fetch`, `vendor`), a command with startup options it cannot read included.
   No client has started yet.
3. It installs handlers for SIGINT, SIGTERM, SIGHUP and SIGQUIT, and starts the
   client with the arguments as given (startup options, command, `run --`
   program arguments). A signal that comes before the client is bound waits and
   is sent to it; one that comes after is forwarded. The gate returns the
   client's status (128+N for a client killed by signal N). A `bazel run` that
   names no `--script_path` of its own gets one, before its `--`: the client
   builds and writes a script, and the gate runs the script as its own child.
   Bazel 9's client, run plain, goes on to exec the program with no check for
   a signal after its build, and its handler only cancels the server, so a
   signal there would be swallowed and the program would run on; the cancel
   of a CI step reaches `tools/ci_test_driver` through the gate (db7042c84,
   5d438d0e7). The rule: a SIGINT, SIGTERM, SIGHUP or SIGQUIT reaches the
   program, or the program never runs and the gate exits 128+N. A signal from
   the start until the program may start (during the build, after the build
   client exited, or one the client swallowed) cancels the program; one while
   the program starts waits and is sent to it; one while it runs is forwarded.
   Only one that comes after the program exited is lost: the program ran, and
   the status is the program's. Python runs the handler in the gate's main
   thread between two bytecodes; the gate drops the exited build client, ends
   the build phase, then reads the cancels, so each signal is read as a cancel
   there or waits for the program. A `run` with a `--script_path` of its own is
   a build, and the gate runs no program.
4. For the pre-merge command, `test --config=presubmit //...`, it appends
   `--build_event_json_file=PATH` (the only flag it ever adds besides a run's `--script_path`), and after
   the client exits it writes the pre-merge record and runs the diff-coverage
   step: see "The pre-merge record". The step's clients are supervised the same
   way, one after the other; a signal that comes between two of them cancels
   the run (exit 128+N) rather than being lost.

The disk check is always on: no environment variable, argument or other switch
turns it off (F214, "no escape hatch"; `NoSwitchTest` in `bazel_gate_test.py`
runs commands under many names of a switch, and under every kind of command, to
show that each is refused for want of space and starts no client). Variables of
the old queue (`DCFS_BAZEL_GATE_LANDING`, `DCFS_BAZEL_GATE_TRACE`,
`DCFS_GATE_CLAIM`) mean nothing now and are ignored.

`bash_guard` still refuses a heavy Bazel command that does not go through the
wrapper, so the disk check and the record cannot be skipped by mistake.

Tests: `bazel_gate_test.py` (the guard, the disk check, that nothing is
queued or appended, signals and exit status, the exec loop, the no-switch tests)
and `premerge_test.py` (the wrapper as a process with a fake `bazel`).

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
(`premerge`, `test_graph`; an exception or a `SystemExit` at import, as a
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
