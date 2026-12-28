<!-- SPDX-License-Identifier: PolyForm-Noncommercial-1.0.0 -->
# Agent tools

Machine guards for the agents that work on dcfs: the Bash guard, with the
diff-coverage and coverage-baseline checks the history gate and CI call. They
are not part of dcfs: nothing in the dcfs build or tests depends on them. The
old process tooling (foreman, review verdicts, merge queue, `merge_lane`,
test-first proof, dashboard) was deleted on 2026-12-10, when russ dropped that
process; the Bazel gate, `bazel_gate.py`, went on 2026-12-27 (russ: "Drop the
gate, replace it with a launcher script"). What lands a change now is
`history_gate` (`AGENTS.md`, "How a range lands"), which runs every test of the
tree at the tip through Bazel. The pre-merge tier (`premerge.py`, its record and
its diff-coverage step) was deleted on 2026-12-19 too (russ: "Delete it"):
nothing read the record.

## tools/bazel

Agents, CI and the repository's own tools start Bazel as
[`tools/bazel`](/tools/bazel), so that nothing has to be installed (russ,
2026-12-27: "I want the repo entirely self-contained"). It downloads the
Bazelisk that it pins to `~/.cache/dcfs/`, checks its hash and starts it. An
installed Bazelisk runs the script in Bazel's place, so a person's plain `bazel`
does the same. Before it starts Bazel, the script:

- refuses `--test_timeout` on `test` and `coverage` (russ, 2026-12-23: "Yes you
  may"), unless `--nocache_test_results` is there. The action that the executors
  cache holds the test's limit, so a result made with another limit than the
  target's own is run again by everyone else (318 of the 321 tests one gate ran
  that day);
- gives `coverage`, and `--config=asan`, `ubsan`, `msan` or `tsan`, an output
  base of its own, with the links `bazel-coverage-*` or `bazel-sanitizer-*`. One
  server holds the analysis of one configuration: the sanitizers were 108 of the
  189 analyses discarded in nine hours of 2026-12-24. A server left idle ends
  after 90 minutes for coverage, which every presubmit runs, and 15 for a
  sanitizer. A command that names its `--output_base` is left as it is, and so
  is a sanitizer on a GitHub runner, whose toolchain is in the default base;
- adds the commit, the branch and a tag for what runs the build (`gate`, `lane`,
  `cloud` or `github`) as `--build_metadata`, by which BuildBuddy filters;
- lowers the priority of every command but `run`.

Tests: `//tools:bazel_script_test`.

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
that runs `kill` or `pkill`: stop a process only by its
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
| `pkill -f` / `pgrep -f` whose pattern matches the command text (the shell's own command line) | [`rule-no-pkill-self`](https://github.com/eatnumber1/bedrock/blob/main/docs/rules/agents/no-pkill-self.md) |
| a `bazel` command in the main checkout, run by a lane agent (a session whose project directory is a lane, or any subagent) | [`rule-cd-into-lane`](https://github.com/eatnumber1/bedrock/blob/main/docs/rules/agents/cd-into-lane.md) |
| `bazel run` with `--config=fast` before `--` | [`rule-no-bazel-run-fast`](https://github.com/eatnumber1/bedrock/blob/main/docs/rules/process/no-bazel-run-fast.md) |
| `git reset --hard` where `git status` shows changes to tracked files, unless an earlier `git commit`, `stash` or the like in the command may clean the tree | [`rule-no-reset-hard-dirty`](https://github.com/eatnumber1/bedrock/blob/main/docs/rules/process/no-reset-hard-dirty.md) |
| `bazel ... \| tail`, `\| head` or `\| grep` when an `&&` follows it, unless `set -o pipefail` came first | [`rule-no-pipe-bazel`](https://github.com/eatnumber1/bedrock/blob/main/docs/rules/process/no-pipe-bazel.md) |
| a test run outside Bazel: `python3 x_test.py` (any python, options, `time`/`nohup`/`env`, pipelines, `sh -c` scripts), `bash x_test.sh`, `./x_test.py`, a test binary (`./bazel-bin/.../x_test`), `pytest`, `python3 -m unittest`/`-m pytest`/`-m ..._test`; not reading, editing or committing a test file, `bazel`, or a script not named `*_test` | [`rule-no-direct-test-run`](https://github.com/eatnumber1/bedrock/blob/main/docs/rules/process/no-direct-test-run.md) |
| `kill`, `pkill` or `killall` of a process that is not yours: its working directory is not under your lane (or its `.gate` tree) and it was not started by your agent (the nearest agent CLI above the hook, or a descendant of it); the refusal names the owner's lane. `kill $VAR`, process groups and `pkill` selectors other than a name (`-u`, `-P`, `-t` ...) cannot be checked and are refused; so is a `/proc` entry that cannot be read. An orphan (its owner provably gone: session leader dead or reparented to init or a subreaper, no live agent above it, in its session or with its lane as directory, same user) may be killed, and the hook says which case applied | [`rule-kill-only-your-own`](https://github.com/eatnumber1/bedrock/blob/main/docs/rules/process/kill-only-your-own.md) |
| `sed -i` or `--in-place`, however it is spelled, also through `xargs`, `find -exec`, `sh -c` and `eval`; a `sed` that writes no file is left to the permission check | [`rule-no-sed-in-place`](https://github.com/eatnumber1/bedrock/blob/main/docs/rules/agents/no-sed-in-place.md) |
| `git commit` with `--no-verify` or `-n` (also in a cluster, `-an`) and `git merge --no-verify`, which skip the commit-msg hook, also through `xargs`, `find -exec`, `sh -c` and `eval` | [`rule-no-commit-no-verify`](https://github.com/eatnumber1/bedrock/blob/main/docs/rules/process/no-commit-no-verify.md) |
| `git stash drop` or `git stash pop` that names no entry, or in one command with the `git stash` before it, also through `xargs`, `find -exec`, `sh -c` and `eval` | [`rule-name-the-stash`](https://github.com/eatnumber1/bedrock/blob/main/docs/rules/process/name-the-stash.md) |

It reads the command as a shell would, without expanding anything
(`shell_command.h`), and allows what it cannot read: a quote or a here-document
that does not end, a `cd` into a variable. A `kill`, `pkill` or `killall` with a
target or a pattern that it cannot read is refused instead. It looks behind
`timeout`, `env`, `sudo` and the like, behind `if` and `{`, and, for the rules
on tests, kills, sed, skipped hooks and stashes, into the script of `sh -c` and
`eval` and the commands of `xargs` and `find -exec`; not into `python -c` code.

A hook input that is not as documented is refused with a message naming the
cause (F813): not JSON, no `tool_name`, or a Bash or Monitor call with no
command (a Monitor WebSocket watch, which has `ws` instead, runs no shell and is
allowed). The harness's contract changed, and an allow would leave every rule
off silently. What the program cannot report itself (it does not start, or
takes too long) is blocked by `"onFailure": "block"` in the hook entry (Claude
Code 2.1.295 and later; the hooks reference, "Block the action when a hook
fails"). Polling loops and Docker without `sg docker` are not refused (russ,
2026-10-20).

### Installing it

The hook in `.claude/settings.json` runs a copy of the program, the file
`.guard/bash_guard` of the main checkout, from every lane: Bazel cannot build it
for each command. A session of a lane runs the main checkout's copy, not one of
its own (russ, 2026-11-19: "Go ahead and make the change yourself"). To put the
copy there, or a new one after a change to the guard has landed, run in a lane
that is up to date with main:

```bash
tools/bazel run //tools/agents:install
```

It refuses when the main checkout's sources of the guard are not those of the
lane, so a change installs only once it is on main. Beside the copy it writes
the hashes of its sources, `sources.sha256`. A copy whose sources have changed
since goes on judging by the rules it has, and says with each command that it is
out of date: a guard that refused would stop every agent of the machine at each
change. Until someone installs it, a new or stricter rule is not in force.

Where no copy is installed (a new clone or cloud container), the hook refuses
every command but the install. So the main checkout takes the commit that brings
the C++ guard before the lanes do, in two steps, each run by a session of the
main checkout and not by a worker. First it moves to the commit that makes
`tools/bazel` the way to start Bazel: the guard from before it refuses every
`tools/bazel run`. Then it takes the rest and installs the guard in one command:

```bash
git merge --ff-only origin/main && tools/bazel run //tools/agents:install
```

A lane takes that commit after it. A lane that has not taken it still starts
`tools/agents/bash_guard.py` of the main checkout, which runs the hook that the
main checkout's settings have (F4110 deletes it).

Tests: `//tools/agents:bash_guard_test` (the rules) and
`//tools/agents:installed_guard_test` (the program, the install and the hook's
command).

## diff_coverage_check

Checks that every line and branch a range of commits adds or touches is covered
by a test, or listed in `docs/coverage.md` with its reason (plan step 25.39a;
`docs/rules/style/never-lower-coverage.md`). The coverage gate checks only that
the total does not fall below the baseline. It is one command in
`//tools/diff_coverage` (C++) and is listed here because CI and `history_gate`
call it:

```bash
cd ~/Sources/dircachefs/lanes/lane-N
tools/bazel run //tools/diff_coverage:check -- --base=FIRST^ [--lcov=PATH]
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
  `bazel coverage` run, by the link to coverage's own
  output base. `bazel-out` is never read: an old report there would be judged
  as if it were new. With it, any report, the raw one or the one CI publishes
  (`ci-coverage/coverage.lcov`: `SF`, `DA` and `BRDA` records of `dcfs/`,
  `bench/` and `tools/`); it must have been made at `HEAD`: the line numbers of
  the diff are the line numbers of the report. Take it from the CI run of the
  pushed commit (artifact `coverage-lcov`) or make it by running
  `tools/bazel run //tools:ci_test_driver -- --coverage` with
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
- **The gate's cheap groups as a tool** (F4051, F4055): to know whether the
  gate would refuse `MAIN..HEAD` before a slot is taken, run the gate itself
  with the one flag, from the clean lane. It is a tool, not a step of a
  landing:

  ```bash
  cd ~/Sources/dircachefs/lanes/lane-N
  tools/bazel run //tools:history_gate -- --record-in ~/Sources/dircachefs \
      --before-tests MAIN HEAD
  ```

  The gate runs in three groups. Group 1 (the tools built at BASE, the commit
  subjects, the baseline, `weakens_tool` and `grows_tool`) runs whole, says
  every refusal and ends the gate if there is one, in a minute or two. Group 2
  (the analyzer's dependents; the named tree checks; the run set, which finds a
  test that no longer runs at TIP and `weakens_tool` alone cannot see) says each
  refusal whole, text and fix, the moment it is known
  (`history gate: REFUSED so far: ...`), goes on to its end and then ends a
  landing with all of them once more, and a line that says that the build, the
  coverage and the tests were NOT judged. The coverage stages (the analysis of
  the tree under coverage; diff coverage, both rounds for `dcfs/`) and group 3
  (every test of `//tools`, the formal models, AFTER) run side by side, only
  when the others passed; a test of `//tools` that fails ends both at once.
  `--before-tests` runs groups 1 and 2, the build of every target and the
  coverage stages with the gate's own code, so the answer is the gate's, and
  goes on to the coverage after a refusal of group 2, so that it has every
  refusal at once; it leaves out group 3, says so in its last line, asks for
  no CPU group (it is no landing) and records nothing: that line is
  `history gate: before tests: ...: no pass of the range, nothing recorded`,
  never `PASSED`; CI's modes are
  refused with it, and `--record-in REPO` only names where it reads the kept
  lists of passed gates (BASE's list lies in the repository its pass was
  recorded in, as a rule another lane's): it keeps and records nothing there
  either. Exit 0, 1, 2 as the gate's. BASE's gate judges, as for the whole
  gate; a BASE from before the flag is told to rebase on main, and nothing
  runs. The whole gate keeps TIP's list of tests (F4059) for the next one as
  soon as the run set found nothing lost, also if it refuses later; it is
  `--before-tests` that never writes one.
- Self-checks: `//tools/diff_coverage:diff_coverage_test` (a report and
  changed lines: an uncovered new branch, line and block refused; a covered
  change, a listed line and an untouched uncovered line accepted) and
  `//tools/diff_coverage:check_test` (the command over a repository made in a
  temporary directory: a range, the empty range, nothing written into the
  tree). `tools/bazel test //tools/...` runs them.
- CI: the `coverage` job runs it on the report it just made, over
  `github.event.before..HEAD` (pushes) or the pull request's base and the
  merge commit (`//tools/diff_coverage:check_test` pins the call).

## gated_files_tool

Checks a range of commits against the coverage baseline (plan step 25.62,
F242, `docs/rules/process/coverage-baseline.md`). It lives in `//tools` (C++,
`tools/gated_files.h`); `history_gate` runs it on the range it gates. The list
of files only russ may change and the `Russ-approved:` trailer were removed
(russ, 2026-12-13: "get rid of it", `tools/gated_files.h`); the tool's name
stays until a follow-up renames it.

```bash
tools/bazel run //tools:gated_files_tool -- --first=REV --last=REV [--workspace=DIR]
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
