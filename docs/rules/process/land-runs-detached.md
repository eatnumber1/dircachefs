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
index_text: Start land detached from any limit of its caller, since a batch's presubmit takes hours and a land waits for the batch that holds its commit; a land that was cut off while it waited left its commit queued, so to retry run land again with the tip unchanged, and change a queued commit only when the commit itself must change (Main, 2026-12-06, row F1384).
---

**Land runs detached, under no caller's limit, and is retried only with the
tip unchanged** (Main's ruling, 2026-12-06, `docs/plan/followups/F1384.tsv`,
not russ's words: "run land detached (run_in_background), never under a
caller limit, and retry only with the unchanged tip").

- Start land detached from any limit of its caller (in Claude Code, a Bash
  command with `run_in_background`), and wait for it to end. A batch's
  presubmit is the whole tree and takes hours, and a land whose commit
  another land's batch holds waits for that batch
  (`tools/agents/README.md`, "land").
- A land that ended while it waited lost nothing: its commit is still
  queued, and it is tested with its batch while a land runs the queue. When
  no land runs the queue (its runner stopped or was killed), the queued
  commits wait until a land runs again: run land again with the same tip.
  A receipt under `merge_queue_results/` in the dashboard directory says
  how a commit's batch ended; old receipts are pruned.
- To retry, run land with the tip unchanged. Change a queued commit only
  when the commit itself must change, never to retry a land: a new tip
  replaces the queued one, and when the replaced commit is in the batch
  under test, that batch, with every other member's wait, starts again. No
  check refuses a changed tip that only retries yet
  (`docs/plan/followups/F1387.tsv`).

Why (the Concierge's account, 2026-12-06, row F1384): on 2026-12-06 a land
of a one-line change was cut off by its caller's two-hour limit while it
waited for a batch, its commit was amended and landed again, and the
runner threw away a test about ninety minutes old and started again with
both members.
