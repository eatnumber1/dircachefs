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
index_text: Run land in the background with no caller limit, since a batch's presubmit takes hours and a land waits for the batch that holds its commit; a land that was cut off left its commit queued, so run land again only with the tip unchanged and never amend or re-review a queued commit (Main, 2026-12-06, row F1384).
---

**Land runs detached, under no caller's limit, and is retried only with the
tip unchanged** (Main's ruling, 2026-12-06, `docs/plan/followups/F1384.tsv`,
not russ's words: "run land detached (run_in_background), never under a
caller limit, and retry only with the unchanged tip").

- Start land as a background command (the Bash tool's `run_in_background`),
  and wait for it to end. A batch's presubmit is the whole tree and takes
  hours, and a land whose commit another land's batch holds waits for that
  batch (`tools/agents/README.md`, "land").
- A land that ended while it waited lost nothing: its commit is still
  queued, and the runner lands it with its batch. The receipt under
  `merge_queue_results/` in the dashboard directory says how it ended.
- Run land again only with the tip unchanged. Do not amend, rebase or
  review again a commit that is queued: a new tip replaces the queued one,
  and the batch under test, with every other member's wait, starts again.

Why (the Concierge's account, 2026-12-06, row F1384): on 2026-12-06 a land
of a one-line change was cut off by its caller's two-hour limit while it
waited for a batch, its commit was amended and landed again, and the
runner threw away a test about ninety minutes old and started again with
both members.
