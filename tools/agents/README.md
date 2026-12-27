<!-- SPDX-License-Identifier: PolyForm-Noncommercial-1.0.0 -->
# Agent tools

Machine guards for the agents that work on dcfs: the Bash guard and the
Bazel gate, with the diff-coverage and coverage-baseline checks the presubmit
and CI call. They are not part of dcfs: nothing in the dcfs build or tests
depends on them. The old process tooling (foreman, review verdicts, merge
queue, `merge_lane`, test-first proof, dashboard) was deleted on 2026-12-10,
when russ dropped that process; the admission queue, caps and submission locks
of `bazel_gate.py` went on 2026-12-19. What submits a change now is
`presubmit` (`AGENTS.md`, "How a range is submitted"), which runs every
test of the tree at the tip through Bazel. The pre-merge tier (`premerge.py`,
its record and its diff-coverage step) was deleted on 2026-12-19 too (russ:
"Delete it"): nothing read the record.

`followups.py` is the reader of the rows of `docs/plan/followups/` that
`tools/repo_shape.py` uses (no command line), and `gate_adversary.py` holds
test helpers that attack a gate; each has its own tests (`followups_test.py`,
`gate_adversary_test.py`).

## bazel_gate

The Bazel wrapper. It checks disk space, runs only the pinned Bazel launcher
and supervises the client. It admits
nothing, queues nothing and limits nothing (russ, 2026-12-19, on the admission
queue that was here: "I agree with your recommendation. Delete the queue."; on
its caps: "Delete the caps"). What holds a machine's load is Bazel's own limits
and the remote executors
([rule](/docs/rules/process/parallelism-and-budget.md)).

Invoke it directly, not through `bazel run`:

```bash
python3 -I tools/agents/bazel_gate.py test --config=fast //tools/...
python3 -I tools/agents/bazel_gate.py bazel build //dcfs:dcfs
python3 -I tools/agents/bazel_gate.py bazelisk test //tools/agents/...
```

What `main` does, in order:

1. It refuses (exit 1) any command that may run an action while the
   filesystem of `~/.cache/bazel` (or of the image behind it, on a loop
   device) has under 14 GiB or 5% of its inodes free (F1109: a cold lane
   costs 9.1 GiB, and a full disk failed every run with ENOSPC). The message
   says what to do: delete nothing yourself, stop and tell Integration
   (`docs/rules/process/bazel-output-bases.md`). "May run an action" is
   every command not in `NO_ACTION` (`query`, `cquery`, `aquery`, `info`,
   `shutdown`, `version`, `help`, `license`, `clean`, `dump`,
   `canonicalize-flags`, `mod`, `fetch`, `vendor`), a command with startup
   options it cannot read included.
   No client has started yet. It also refuses a `test` or `coverage` command
   with `--test_timeout` (russ, 2026-12-23: "Yes you may"): the action the
   executors cache holds the test's limit, so a result made with another limit
   than the target's own is run again by every other lane and by the presubmit
   (318 of the 321 tests one presubmit ran that day), while the lane that made
   it shows it as cached. Allowed with `--nocache_test_results`, which shares
   nothing. A limit in a bazelrc is not looked at (CI's `prepare.sh` sets one
   for hosts without KVM).
2. It resolves the launcher, and runs only a file whose sha256 is the pin:
   `PIN_VERSION`, `PIN_SHA256` and `PIN_URL` at the top of
   `bazel_gate.py` (bazelisk v1.29.0; the release's own `.sha256` agrees).
   `.github/ci/prepare.sh` reads the same three lines, so CI and a machine run
   the same launcher and no number is written twice; the pin is in the wrapper
   because `tools/presubmit_main.cc` copies BASE's `tools/agents/*.py` into
   its scratch and nothing else, so a separate data file would not travel.
   The order, for a launcher named `bazel` or `bazelisk` (or left out):
   a. the first file of that name on `PATH` whose hash is the pin (CI's, which
      `prepare.sh` installed: no second download there). A file of another
      hash, a shim or a bazelisk 1.25.0, is skipped, never run;
   b. `~/.cache/dcfs/bazelisk-v1.29.0`. A copy whose hash is not the pin is
      refused (it says what the file's hash is and to delete it);
   c. none: the pinned release is downloaded to a temporary name in
      `~/.cache/dcfs/`, checked against the pin, made executable and renamed
      into place. Rename is atomic, so two wrappers that download at once
      both end with a verified file, and a failed or wrong download leaves
      nothing. Offline, the refusal names what was found on `PATH`, the URL,
      the error and the file to copy a release to.
   A launcher given by path (as in `bazel_gate.py /usr/bin/bazel ...`) is held
   to the same hash, so the machine's `/usr/bin/bazel` (bazelisk 1.25.0) is
   refused by path: leave the launcher out. This replaces the old refusal of a
   `bazel` that is a wrapper of the gate (F277c: two processes exec'd each
   other): the exec is of a file with the pinned hash, which a shim or a copy of
   the gate never has, so that loop cannot start. The wrapper reads only `PATH`
   and `HOME`; no variable, argument or other switch runs another launcher
   (`LauncherPinTest` in `bazel_gate_test.py`). One limit: the hash is read,
   then the file is exec'd, so a user who can replace a file between the two can
   defeat it.
3. It installs handlers for SIGINT, SIGTERM, SIGHUP and SIGQUIT, and starts the
   client with the arguments as given (startup options, command, `run --`
   program arguments), at nice 10 and, where a user's systemd runs, in the CPU
   group the lanes share (`app-dcfs_lanes.slice`, beside a presubmit's own
   group); the Bazel server it starts keeps both; a run's program has neither. A
   signal that comes before the client is bound waits and is sent to it; one
   that comes after is forwarded.
   The gate returns the client's status (128+N for a client killed by signal N).
   A `bazel run` that names no `--script_path` of its own gets one, before its
   `--`: the client builds and writes a script, and the gate runs the script as
   its own child. Bazel 9's client, run plain, goes on to exec the program with
   no check for a signal after its build, and its handler only cancels the
   server, so a signal there would be swallowed and the program would run on;
   the cancel of a CI step reaches `tools/ci_test_driver` through the gate
   (db7042c84, 5d438d0e7). The rule: a SIGINT, SIGTERM, SIGHUP or SIGQUIT
   reaches the program, or the program never runs and the gate exits 128+N. A
   signal from the start until the program may start (during the build, after
   the build client exited, or one the client swallowed) cancels the program;
   one while the program starts waits and is sent to it; one while it runs is
   forwarded. Only one that comes after the program exited is lost: the program
   ran, and the status is the program's. Python runs the handler in the gate's
   main thread between two bytecodes; the gate drops the exited build client,
   ends the build phase, then reads the cancels, so each signal is read as a
   cancel there or waits for the program. A `run` with a `--script_path` of its
   own is a build, and the gate runs no program.

   With a launcher that swallows the four signals and does not exec its client
   (bazelisk 1.25.0 was seen to swallow SIGTERM), the wrapper can send only to
   the launcher it started, so what it guarantees is this and no more
   (`SwallowedSignalTest`). A `bazel run`: the program never starts after a
   signal, and the exit is 128+N, as above; the build itself is not cancelled
   and ends on its own, because the signal never reached the client. Any
   other command: the signal is sent to the launcher, which keeps it; the
   client behind it does not hear it, and the wrapper returns the launcher's
   own status, not 128+N, when it ends. A pinned launcher is meant not to do
   this (see "Measured" below), which is why only one is run.

Measured (2026-12-19, this machine, the pinned bazelisk v1.29.0 downloaded by
the wrapper's own path, one remote `bazel test` of `bazel_gate_test` while it
ran): the wrapper's child, the process it started from the launcher, was the
Bazel client itself (`/proc/PID/exe` the Bazel binary under
`~/.cache/bazelisk/downloads/`, no bazelisk process between): v1.29.0 execs the
client and does not stay as a parent. One SIGTERM to the wrapper's PID reached
it: the client printed "Bazel caught terminate signal; cancelling pending
invocation", the client was gone and the wrapper's exit status was 8, Bazel's
own status for an interrupted build. bazelisk 1.25.0 (`/usr/bin/bazel`) was not
measured: the wrapper refuses it, and Bazel may not be run another way.

The only flags it ever adds are a run's `--script_path` and those that give a
`coverage` command, and one with `--config=asan`, `ubsan` or `msan`, an output
base of its own (`apart`): `--output_base` (the lane's own, with `-coverage` or
`-sanitizer` after it), `--max_idle_secs` (90 minutes for coverage, which every
submission runs, and 15 for a sanitizer) and `--symlink_prefix=bazel-coverage-`
or `bazel-sanitizer-`. So a sanitizer's logs
are in `bazel-sanitizer-testlogs`, which the wrapper says each time;
`bazel-testlogs` stays the plain build's. On a GitHub runner a sanitizer's job
keeps the default base, where its toolchain is. One server holds the analysis of
one configuration, so coverage in the lane's base discarded the analysis of
every other command and the other way round. Measured on 2026-12-23 in one lane:
the next test after coverage took 5 to 9 s with nothing discarded; coverage
itself 274 s the first time in its base, 90 s on a new server and 4 s on a live
one, whose memory was 0.74 GB. A command that names its `--output_base` is left
as it is (CI's coverage job). A lane's `-coverage` and `-sanitizer` bases go
when its own does. The sanitizers were 108 of the 189 analyses discarded in nine
hours of 2026-12-24. A `--copt` on the command line is another configuration
too, and was 52 of them: leave it out.

Before a command that may run an action the wrapper says in how many other
checkouts Bazel runs now, with the load (`others_running`), and from as many as
the machine has CPUs on, to start only what cannot wait. It stops nothing and
queues nothing; on a GitHub runner it says nothing.

To `build`, `test`, `run` and `coverage` the wrapper adds `--build_metadata`
flags (`described`): the commit, the branch, and a tag for what runs the build,
`gate`, `lane`, `cloud` or `github`. BuildBuddy shows them and filters by them.
They are part of no action's key.

The disk check and the pin are always on: no environment variable, argument or
other switch turns either off (F214, "no escape hatch"; `NoSwitchTest` in
`bazel_gate_test.py` runs commands under many names of a switch, and under every
kind of command, to show that each is refused for want of space and starts no
client). Variables of the old queue (`DCFS_BAZEL_GATE_LANDING`,
`DCFS_BAZEL_GATE_TRACE`, `DCFS_GATE_CLAIM`) mean nothing now and are ignored.

`bash_guard` still refuses a heavy Bazel command that does not go through the
wrapper, so the disk check cannot be skipped by mistake.

Tests: `bazel_gate_test.py` (the guard, the disk check, that nothing is queued
or appended, signals and exit status, the launcher pin and its download, a
launcher that swallows signals, that prepare.sh holds no pin, the no-switch
tests).

## bash_guard

A PreToolUse hook on Bash and Monitor (step 25.67, with 25.45 item 6;
Monitor runs a shell command too, so the matcher names both) that refuses the
commands the process rules forbid, before they run. Claude Code passes the
tool call as JSON on stdin (`tool_name`, `tool_input.command`, `cwd`, which
follows the shell's `cd`, and `agent_id` inside a subagent); a refusal is exit
code 2 with the reasons on stderr, which Claude Code shows the agent; anything
else exits 0, except a malformed input or a failure of the guard itself,
which exit 2 (F813, below). Each message names the rule's anchor and gives
the one-line fix.

The hook also returns one reminder as nonblocking context before a command
that runs `kill` or `pkill` (`kill_reminder`): stop a process only by its
exact, checked PID (`AGENTS.md`, "Kill only your own processes"). This
uses stdout JSON with
`hookSpecificOutput.hookEventName: PreToolUse` and `additionalContext`,
without a permission decision, per Claude Code's
[PreToolUse decision control](https://code.claude.com/docs/en/hooks#pretooluse-decision-control)
(read 2026-10-25). Existing refusals still exit 2; reminders never grant
permission or introduce a refusal. Unrelated commands remain silent. Only a
command counts, not a mention in a string, a substitution or a here-document.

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
| `sed -i` or `--in-place`, however it is spelled, also through `xargs`, `find -exec`, `sh -c` and `eval`; a `sed` that writes no file is left to the permission check | [`rule-no-sed-in-place`](/docs/rules/agents/no-sed-in-place.md) |
| `git commit` with `--no-verify` or `-n` (also in a cluster, `-an`) and `git merge --no-verify`, which skip the commit-msg hook, also through `xargs`, `find -exec`, `sh -c` and `eval` | [`rule-no-commit-no-verify`](/docs/rules/process/no-commit-no-verify.md) |
| `git stash drop` or `git stash pop` that names no entry, or in one command with the `git stash` before it, also through `xargs`, `find -exec`, `sh -c` and `eval` | [`rule-name-the-stash`](/docs/rules/process/name-the-stash.md) |

It parses with `shlex` and allows what it cannot parse (an unbalanced quote, a
here-document that does not end, a `cd` into a variable, an invalid regex; a
`kill`, `pkill` or `killall` with a pattern it cannot read is refused instead).
It reads on after a here-document, whose body is no command. It looks inside
the script of `sh -c`/`bash -c`/`zsh -c`/`dash -c` and `eval` for
`rule-no-direct-test-run`, `rule-kill-only-your-own`, `rule-no-sed-in-place`,
`rule-no-commit-no-verify` and `rule-name-the-stash`, not inside `python -c` code or here-documents.
A hook input it cannot read (not JSON, nested or large
beyond what it can hold, not an object), one with no `tool_name` string (the
hook is registered for Bash and Monitor only, so the key was renamed), a Bash
or Monitor call with no command string (a Monitor WebSocket watch, which has
`ws` instead of `command`, runs no shell and is allowed), or an exception of
its own, is refused with a message naming the cause (F813): the harness's
contract changed or the guard broke, and an allow would leave every rule off
silently. A failed import of `bazel_gate` (an exception or a `SystemExit` at
import, as a dirty main checkout can cause since the hook runs its copy) is
caught: every rule that needs no import stays in force, an unwrapped Bazel
command is refused naming the failure (the stand-in has no free command, so
`bazel shutdown` too), and a wrapped one is judged by the other rules only,
since `bazel_gate.py` cannot start when its imports fail (F1132). What the
program cannot report itself (a failed import of `bash_guard.py` itself,
`python3` not starting, the timeout) is blocked by `"onFailure": "block"` in
the hook entry (Claude Code 2.1.295 and later; the hooks reference, "Block the
action when a hook fails"). Polling loops and Docker without `sg docker` are
not refused (russ, 2026-10-20). Registered in the checked-in
`.claude/settings.json`, which runs the main checkout's copy from every lane
(`${CLAUDE_PROJECT_DIR%%/lanes/*}`; russ, 2026-11-19: "Go ahead and make the
change yourself"). So a lane's edit to `bash_guard.py` takes effect only after
it is submitted, and a broken `bash_guard.py` on main refuses the guarded calls
in every lane:

Wrapped Bazel commands still get the existing lane, run-fast and pipeline
checks. Mentioning the wrapper in an `echo` does not authorize another
command; query-only invocations do not require the wrapper.

```json
{"hooks": {"PreToolUse": [{"matcher": "Bash|Monitor", "hooks": [{"type": "command", "command": "python3 -I \"${CLAUDE_PROJECT_DIR%%/lanes/*}\"/tools/agents/bash_guard.py", "timeout": 10, "onFailure": "block"}]}]}}
```

Tests: `//tools/agents:bash_guard_test`.

## diff_coverage_check

Checks that every line and branch a range of commits adds or touches is covered
by a test, or listed in `docs/coverage.md` with its reason (plan step 25.39a;
`docs/rules/style/never-lower-coverage.md`). The coverage gate checks only that
the total does not fall below the baseline. It is one command in
`//tools/diff_coverage` (C++) and is listed here because CI and `presubmit`
call it:

```bash
cd ~/Sources/dircachefs/lanes/lane-N
bazel run //tools/diff_coverage:check -- --base=FIRST^ [--lcov=PATH]
```

- **It writes nothing into the source tree**. It used to take a report
  and a diff from a gitignored directory inside the tree, through two label
  flags, and a session that may not write there could not run it; a check that
  writes into the tree it produces evidence for also leaves that tree
  different. Now it makes the diff itself (`git diff`, with Git's myers
  algorithm whatever the user's `diff.algorithm` says, read from a pipe) and
  reads the report where it is. The tree can be read-only. `ci-coverage/` in
  CI is written by the coverage job, not by this command, which only reads it.
- `FIRST` is the slice's (or the step branch's) first commit; `FIRST^` is the
  base, so the first commit's tests are in the diff. `--head=REV` (default
  `HEAD`) ends the range. The workspace is `BUILD_WORKSPACE_DIRECTORY`, which
  `bazel run` sets; a relative `--lcov` is relative to where `bazel run` was
  run.
- The lcov is Bazel's combined report. Without `--lcov` it is
  `bazel-coverage-out/_coverage/_coverage_report.dat`: the report of the last
  `bazel coverage` run through `bazel_gate`, by the link to coverage's own
  output base. `bazel-out` is never read: an old report there would be judged
  as if it were new. With it, any report, the raw one or the one CI publishes
  (`ci-coverage/coverage.lcov`: `SF`, `DA` and `BRDA` records of `dcfs/`,
  `bench/` and `tools/`); it must have been made at `HEAD`: the line numbers of
  the diff are the line numbers of the report. Take it from the CI run of the
  pushed commit (artifact `coverage-lcov`) or make it by running
  `bazel run //tools:ci_test_driver -- --coverage` with
  `--test_size_filters=small,medium`, whose report is then
  `--lcov=ci-coverage/coverage.lcov`: 40:50 with the test cache off
  and the build cache warm, 12 s when nothing changed (F277c cost note).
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
- **The presubmit's cheap groups as a tool** (F4051, F4055): to know whether the
  presubmit would refuse `MAIN..HEAD` before a slot is taken, run the presubmit
  itself with the one flag, from the clean lane. It is a tool, not a step of a
  submission:

  ```bash
  cd ~/Sources/dircachefs/lanes/lane-N
  bazel run //tools:presubmit -- --record-in ~/Sources/dircachefs \
      --before-tests MAIN HEAD
  ```

  The presubmit runs in three groups. Group 1 (the tools built at BASE, the
  commit subjects, the baseline, `weakens_tool` and `grows_tool`) runs whole,
  says every refusal and ends the presubmit if there is one, in a minute or two.
  Group 2 (the analyzer's dependents; the named tree checks; the run set, which
  finds a test that no longer runs at TIP and `weakens_tool` alone cannot see)
  says each refusal whole, text and fix, the moment it is known
  (`presubmit: REFUSED so far: ...`), goes on to its end and then ends a
  submission with all of them once more, and a line that says that the build,
  the coverage and the tests were NOT judged. The coverage stages (the analysis
  of the tree under coverage; diff coverage, both rounds for `dcfs/`) and group
  3 (every test of `//tools`, the formal models, AFTER) run side by side, only
  when the others passed; a test of `//tools` that fails ends both at once.
  `--before-tests` runs groups 1 and 2, the build of every target and the
  coverage stages with the presubmit's own code, so the answer is the
  presubmit's, and goes on to the coverage after a refusal of group 2, so that
  it has every refusal at once; it leaves out group 3, says so in its last line,
  asks for no CPU group (it is no submission) and records nothing: that line is
  `presubmit: before tests: ...: no pass of the range, nothing recorded`,
  never `PASSED`; CI's modes are
  refused with it, and `--record-in REPO` only names where it reads the kept
  lists of passed presubmits (BASE's list lies in the repository its pass was
  recorded in, as a rule another lane's): it keeps and records nothing there
  either. Exit 0, 1, 2 as the presubmit's. BASE's presubmit judges, as for the
  whole presubmit; a BASE from before the flag is told to rebase on main, and
  nothing runs. The whole presubmit keeps TIP's list of tests (F4059) for the
  next one as soon as the run set found nothing lost, also if it refuses later;
  it is `--before-tests` that never writes one.
- Self-checks: `//tools/diff_coverage:diff_coverage_test` (a report and
  changed lines: an uncovered new branch, line and block refused; a covered
  change, a listed line and an untouched uncovered line accepted) and
  `//tools/diff_coverage:check_test` (the command over a repository made in a
  temporary directory: a range, the empty range, nothing written into the
  tree). `bazel test //tools/...` runs them.
- CI: the `coverage` job runs it on the report it just made, over
  `github.event.before..HEAD` (pushes) or the pull request's base and the
  merge commit (`//tools/diff_coverage:check_test` pins the call).

## gated_files_tool

Checks a range of commits against the coverage baseline (plan step 25.62,
F242, `docs/rules/process/coverage-baseline.md`). It lives in `//tools` (C++,
`tools/gated_files.h`); `presubmit` runs it on the range it judges. The list
of files only russ may change and the `Russ-approved:` trailer were removed
(russ, 2026-12-13: "get rid of it", `tools/gated_files.h`); the tool's name
stays until a follow-up renames it.

```bash
bazel run //tools:gated_files_tool -- --first=REV --last=REV [--workspace=DIR]
```

- `--first=REV`: the first commit of the range, included. `--last=REV`: the
  last. `--workspace=DIR`: the checkout; default `$BUILD_WORKSPACE_DIRECTORY`,
  which `bazel run` sets. The work tree may be dirty: the tool only reads
  commits.
- It does nothing unless a commit of the range changes
  `dcfs/coverage_baseline.txt`. Then it reads the file at the first commit's
  parent and at `--last` (`lines 97.27` and `branches 83.97`, once each, two
  decimals) and refuses the range if a value is lower, or if no coverage run
  whose values equal every value that changed is cited by a line of any commit
  message of the range, at the first column:

  ```
  Coverage-run: lines 97.31 branches 84.05 (CI run 18342)
  ```

  the values the coverage gate printed (rounded to two decimals), then where
  the run is in parentheses. One run must have the new value of every value
  that changed; an unchanged value needs none. A line that starts with
  `Coverage-run:` and is not of this form is reported whole as malformed and
  refuses the range. A baseline that cannot be read at `--last` or is not of
  the form is a refusal; one that cannot be read before the range is no
  verdict. The tool cannot tell a run that happened from one that did not: a
  baseline above what CI measures fails the coverage gate.

The report (stdout) is `ACCEPTED` or `REFUSED`, the range, a
`coverage-baseline:` line for a baseline that rose (the old and new values,
the cited run and the commit that cites it) and one `refused:` line per reason.
Exit code 0 is accepted and 3 refused. Any other code means no verdict: 2 when
the check could not be made or the usage is wrong (not an ancestor, a bad
revision), and 1 for a flag Abseil does not know.

The tests are `//tools:gated_files_test` (a scripted git) and the histories in
`tools/testdata/gated_files/` (one `.history` file each: `expect: refused` or
`accepted`, the commits with their files and messages, optionally `range:`,
and `before:` and `after:` lines for the text of the coverage baseline).
