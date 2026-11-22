---
id: rule-agent-timers
kind: local
mechanized: none
audience: [author, orchestrator, rules]
strength: rule
section: agent-timers
order: 10
layout: block
title: Timers
index: process
index_order: 390
index_text: Timers in the codebase stay banned except a wait on what cannot signal and russ's two named exceptions, the quota meter reading (at most hourly from the Stop hook, every 15 minutes from the dashboard refresh timer; russ, 2026-11-22: "Keep 15 minutes") and the daemon's sync-point and idle timer (russ, 2026-10-12, and 2026-10-17: "same intent"); agents may set timers for themselves (russ, 2026-10-17: "The timer ban only applies inside our codebase. Not to agents themselves.").
---

Timers in the codebase stay banned except where
[no timers](/docs/rules/style/no-timers.md) permits a wait on what cannot
signal, and russ has approved two exceptions by name:

- **The quota meter reading** (`dashboard_lanes.py quota`). russ approved
  it on 2026-10-17 at most hourly, from the main session's Stop hook:
  "this violates the no-timers rule. however I approve this exception
  *because* I'm sometimes spending credits out-of-band, meaning you can't
  know about it without polling" (`docs/plan/log.md`, 2026-10-17). Since
  2026-11-08 (commit 217d07d4e, rows F531 and F750) the
  `dcfs-dashboard-refresh` systemd user timer has also run it every 15
  minutes, beside the Stop hook's reading at most hourly
  (`tools/agents/README.md`, "dashboard_lanes"), and russ kept that period
  on 2026-11-22. Main asked: "What period should the meter reading run
  at?", and russ answered "Keep 15 minutes", the option Main described as
  "Ratify what runs now. Waiting work is admitted within 15 min of a
  reading's release, and perishable pools are tracked more closely. The
  extra polling's cost hasn't been measured; I'd have it measured." Row
  F1220 tracks that measurement (Lamport).
- **The daemon's sync-point and idle timer.** russ approved tying the WAL
  checkpoint to `--sync_interval_sec` as an exception to the no-timers rule
  on 2026-10-12, and on 2026-10-17 confirmed that the one-shot idle timer
  is that exception: "same intent" (`docs/plan/log.md`, 2026-10-17;
  `docs/plan/phases/25-style-convergence.md`).

Agents themselves may set timers: a self-scheduled wakeup at a quota reset
or a check-back on a long job is fine (russ, 2026-10-17: "The timer ban
only applies inside our codebase. Not to agents themselves.").
