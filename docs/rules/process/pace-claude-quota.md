---
id: rule-pace-claude-quota
kind: local
mechanized: none
audience: [orchestrator]
strength: rule
section: pace-claude-quota
order: 10
layout: bullet
title: Claude quota: reserve and dependencies
index: process
index_order: 640
index_with: live-quota-readings
---

**The Claude plan is the scarce resource** (the orchestrator runs on it and
every coding agent does), and it is spent, never saved: russ, 2026-11-14,
"I'm not asking you to save quota. I'm asking you to spend it well."
Beside the physical checks (a pool's `concurrency` limit, model marks,
fresh readings, the API credit ledger), admission
(`tools/agents/admission.py`) holds it
back for three reasons, not by a daily budget:

- **russ's own interactive use** happens throughout the week (russ,
  2026-10-16: "save a little bit (maybe 5-10%?) for unrelated interactive
  use", then "my interactive use will happen throughout the week. That means
  as we get close to quota reset, you should target getting closer to 100%
  (maybe 95%?)"; 2026-10-18: "Since quotas reset on Friday, let's ramp up
  spend on Thursday to try to get as close to 100% spent as possible
  without going over. Don't worry about me doing out-of-band spend starting
  on Thursday."). Until Thursday the ceiling is the pool's `target` (95%,
  `pools.toml`) less his `reserve` (10 points, set in
  `~/.config/dcfs/pools.toml`) times the share of the time left until
  Thursday; from Thursday his reserve is gone and the ceiling is 99%, as
  close to 100% as fits without reaching the hard limit. The week resets
  Friday 00:00 PT now, so "Thursday" is read as the last 24 hours before the
  reset (Main's reading of his words). No job passes the ceiling, a deciding
  review included.
- **The coordinator turns other pools' work needs later in the week.**
  Spending another pool needs turns of the coordinators above it, and
  those run on Claude. That is a dependency, so the quota held for it
  emerges from the dependency (russ, 2026-11-14: "The relationship should
  emergently produce reserved quotas too, since we may need to save Max to
  spend Yubaba later in the week"): each coordinator in a dispatch chain,
  Main at its root (F941), holds its measured cost per job for the queued
  dependent jobs that its workers' pools, and its own pool, can still run
  before the reset; the holder itself may spend its hold. No share is
  chosen.
- **Preferred work queued now.** Fit work is refused only when committed,
  queued work earlier in russ's order of work
  ([tests and tooling first](/docs/rules/process/tests-and-tooling-first.md))
  would be displaced from the quota
  before it expires (the scarcity witness, `admission_policy.py`).

A fourth refusal,
[week-pool pacing](/docs/rules/process/pace-week-pools-until-planning.md),
stands on top of them while the tracked setting `pace_week_pools` is on
(F976 added it until F971's quota planning landed); on its date F985
deletes it if pacing is off, else asks Main.

Otherwise fit work is admitted (russ, 2026-11-14: "I view both free pools
and paid pools as the same kind of perishable quotas, just with different
windows. Both have work conservation properties."). The daily budget
formula, the Monday to Wednesday targets and the reserve for red pushes
this rule held until F958 are replaced by the three holds above; the
Thursday ramp stays, as the ceiling above.
The orchestrator itself is the largest consumer: lean turns, hands-on work
delegated, Opus implementers only for protocol, identity, oracle and
security-relevant work, Sonnet for routine implementation, Haiku for
mechanical batches. Reviews are not paced down by path: they follow [one
quality bar](/docs/rules/process/one-quality-bar.md).
