# Gemini sub-orchestrator handoff, 2026-10-24

Wound down at Dircachefs Main's request (russ approved). No foreman of this
session is running. Scratch clones are under `/tmp/opencode/gl-1` to `gl-3`
(not lanes); runs are in `~/.cache/dcfs/gemini-runs/` and
`~/.cache/dcfs/foreman-runs/g-*`; the longer log is
`~/.cache/dcfs/sub-orchestrator-gemini.handoff.md`.

## Merged to main

- 25.82 `2669c40f`: `repo_shape` checks untracked, non-ignored files.
- 25.27-0 `7dd8d8ea`: prior-art note for duplicate-code detection.
- 25.70 `7ca6555a`: `tools/agents/harness_report.py`.

## Not merged

- 25.27a1 (AST clone engine on clang's JSON AST): bundled at
  `~/.cache/dcfs/gemini-runs/step-25.27a1.bundle` (`/tmp/opencode/gl-1`,
  branch `step-25.27a1`). Taken back by Main (F61): do not restart from it. The
  Sonnet review is `~/.cache/dcfs/gemini-runs/review-25.27a1-sonnet.txt`.
- 25.72f (production-code magic numbers, 24 commits over main `128d7a9d`):
  `/tmp/opencode/gl-2`, branch `step-25.72f-g`, bundle
  `~/.cache/dcfs/gemini-runs/step-25.72f-g.bundle`. It holds
  sub-orchestrator-1's 15 commits (rebased; conflicts in `dcfs/subprocess.cc` and
  `dcfs/umount_helper.cc` resolved to the typed-fd signatures) and the agy
  Claude Sonnet worker's commits for the rest, two Haiku review rounds
  (`~/.cache/dcfs/foreman-runs/g-25.72f/review1.out`, `review2.out`; their
  findings were fixed in commits up to `77d4b90c`). The last commit,
  `ea84de24`, is **wip and untested**: fix-round-2 edits to `escape.cc`,
  `fsck.cc` and `migrate.cc`, stopped by agy's five-hour limit. The worker
  reported the first full `//tools/...` run at 83 of 85 with two 60 s
  timeouts under load 35 (the four timed-out tests pass with
  `--test_timeout=900`). Before merging: rebase on main, build and run the
  tests of every changed module, `bazel test --config=fast //tools/...`,
  squash with the evidence, deciding review Haiku (no test-first: a refactor).
  The stash `so1: paused mid-slice` of 25.72g is in
  `~/.cache/dcfs/gemini-runs/so1-25.72g-stash.patch`; 25.72g (branch in
  lane-3's repo) and 25.72h are not started by this session.

## Measured pool costs (for the cost model)

- Gemini week: about 180k fresh tokens (input plus output; cache reads do not
  count) per 1%, so a small Flash step cost 3 to 14% (25.82 11%, 25.27-0 14%,
  25.70 about 10%); 25.27a1 cost 30%.
- Argon week: one review round of a 1,000-line diff cost 7 to 35%.
- agy Claude and GPT week: 25.72f used about 50% of the week. A worker that
  schedules itself timers re-reads its context for each timer: leftover
  timers drained several percent of the pool while nothing was running.
- agy's five-hour pool falls about three times as fast as the weekly one; at
  0% a session answers "invalid model selection" or "Individual quota
  reached" and foreman does not stop on its own (kill it).
- Gemini Flash as the only reviewer answered NONE on diffs that Argon and
  Sonnet found real problems in; a Claude review decides.

## Pools when stopped (2026-10-24 about 22:00Z)

Gemini week 45% left, Argon week 38%, agy Claude and GPT week 50% (five-hour
0%, resets in about 2.5 h).
