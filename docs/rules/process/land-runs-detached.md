---
id: rule-land-runs-detached
kind: local
mechanized: none
audience: [orchestrator]
strength: rule
section: merge-through-merge-lane
order: 40
layout: block
title: Land runs detached and is retried unchanged
index: foreman
index_order: 35
index_text: Start land outside its caller's process tree and limits (setsid nohup, a log, and wait on that process; a harness's background command can be capped), since a batch's presubmit takes hours and a land waits for the batch that holds its commit; a land that was cut off while it waited left its commit queued, so to retry run land again with the tip unchanged, and change a queued commit only when the commit itself must change (Main, 2026-12-06 and 2026-12-07, row F1384).
---

**Land runs detached, under no caller's limit, and is retried only with the
tip unchanged** (Main's ruling, 2026-12-06, `docs/plan/followups/F1384.tsv`,
not russ's words: "run land detached (run_in_background), never under a
caller limit, and retry only with the unchanged tip").

- Start land outside its caller's process tree and limits, and wait for
  that exact process to end (Main, 2026-12-07, correcting the example of
  its ruling: "'Detached' must mean outside the harness's process tree and
  limits: setsid nohup with output to a log, stdin from /dev/null, and the
  caller waits on that exact PID"):

  ```sh
  setsid nohup sh -c 'echo $$ > PIDFILE; exec python3 -I \
      lanes/lane-N.gate/tools/agents/land.py --lane N --branch BRANCH' \
      > LOG 2>&1 < /dev/null &
  ```

  PIDFILE then holds land's own PID: the shell writes its PID, `exec` keeps
  it, and land re-executes itself in place. `$!` is not that PID where
  `setsid` forks, which it does when the shell that starts it leads a
  process group (seen 2026-12-07, the Concierge's land of row F1372: `$!`
  was 1727836 and land ran as 1727838). Wait for it in the foreground, as
  [foreground commands](/docs/rules/process/foreground-commands.md) says
  (for example `timeout 590 tail --pid=PID -f /dev/null`, run again while it
  runs), and read how the land ended in LOG. A harness's background command
  is not detached: in an unattended session Claude Code stops a
  `run_in_background` command after 30 minutes by default (10 in a `-p` run
  with a text prompt), and a `timeout` raises that to at most two hours
  unless the environment raises the maximum (Claude Code's tools reference,
  "Time limit for background commands",
  https://code.claude.com/docs/en/tools-reference, read 2026-12-07 by the
  style seat of round f1384f, not by the Concierge). A batch's presubmit is
  the whole tree and takes hours, and a land whose commit another land's
  batch holds waits for that batch (`tools/agents/README.md`, "land"). Land
  does not detach itself yet, and no check refuses an attached land
  (`docs/plan/followups/F1397.tsv`).
- A land that ended while it waited lost nothing: its commit is still
  queued, and it is tested with its batch while a land runs the queue, as
  long as its lane stays clean, on that branch and at that tip; otherwise
  the runner drops it. When no land runs the queue (its runner stopped or
  was killed), the queued commits wait until a land runs again: run land
  again with the same tip. A receipt under `merge_queue_results/` in the
  dashboard directory says how a commit's batch ended; old receipts are
  pruned.
- To retry, run land with the tip unchanged. Change a queued commit only
  when the commit itself must change, never to retry a land: a new tip
  replaces the queued one, and when the replaced commit is in the batch
  under test, that batch, with every other member's wait, starts again. No
  check refuses a changed tip that only retries yet
  (`docs/plan/followups/F1392.tsv`).

Why (the Concierge's account, 2026-12-06, row F1384): on 2026-12-06 a land
of a one-line change was cut off by its caller's two-hour limit while it
waited for a batch, its commit was amended and landed again, and the
runner threw away a test about ninety minutes old and started again with
both members. On 2026-12-07 Erlang's land of row F1357, started as a Claude
Code background command, was stopped at that harness's two-hour cap during
its presubmit (Main's account, 2026-12-07).
