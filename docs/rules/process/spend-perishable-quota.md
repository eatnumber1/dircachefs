---
id: rule-spend-perishable-quota
kind: local
mechanized: none
audience: [orchestrator]
strength: rule
section: model-choice
order: 40
layout: bullet
title: Spend perishable quota
index: process
index_order: 698
index_text: Spend every kind of perishable quota before it expires; the routing foreman tracks how each pool is spent and prompts every foreman and the orchestrator when one drifts (russ, 2026-11-01: "set us up to spend every kind of perishable quota before it expires"; "make sure that the foreman who manages routing is aware that it needs to keep track of this, and prompt all the other foreman, and you the orchestrator, when we're getting off track.").
---

**Spend every perishable quota before it expires** (russ, 2026-11-01: "set
us up to spend every kind of perishable quota before it expires"; "Please
make sure that the foreman who manages routing is aware that it needs to
keep track of this, and prompt all the other foreman, and you the
orchestrator, when we're getting off track."). It refines
[non-perishable credits](/docs/rules/process/non-perishable-credits.md): the
orchestrator still decides the balance, and the foreman that owns model
selection and chains watches the pools and prompts. The routing foreman's
reading of russ's words:

1. it tracks every perishable pool in `~/.config/dcfs/pools.toml` (the
   Claude Max week and session, the Gemini, agy Claude/GPT and Gemini 4
   Argon windows, the ChatGPT Plus and OpenCode Go windows and the free
   daily caps are the pools of 2026-11-01) as used percent, elapsed
   percent of its window and projected percent at reset, against spending
   it by its reset without running out early (the Claude Max week's ceiling
   and holds are in [Claude quota](/docs/rules/process/pace-claude-quota.md));
2. when a pool drifts off plan in either direction (running out early, or
   heading to expire unspent), it messages every foreman with the routing
   change that fixes it and the orchestrator with one line per pool;
3. it does not wait to be asked: it checks at every heartbeat of the
   orchestrator (its periodic wake-up) and after any run that fails on a
   quota.

Liveness is the same duty (Main, 2026-11-01, tightening the rule after a
check labelled idle foremen "moving"):

4. a foreman is *moving* only with a live `foreman.py` run or a change since
   the last check (a commit, a row, a handoff or lane edit), never because of
   a recent turn;
5. a foreman with no live run, no change for over an hour and queued work
   (open rows or inbox items) is *idle with work queued*: the routing
   foreman sends it one inbox message asking it to continue or say what
   blocks it, and the rule applies to the routing foreman too;
6. the dashboard's liveness collector computes that flag per foreman, and the
   NOW view shows it, so the check acts on a computed fact.

Each pool is spent by admission (`tools/agents/admission.py`, F941):
fit work is admitted unless the ceiling (each pool's `target` in
`pools.toml`; on the Claude week with russ's reserve and Thursday
ramp), a measured dependency reservation, or queued preferred work that
would be displaced before it expires holds the quota back
([Claude quota](/docs/rules/process/pace-claude-quota.md)). The pace line
F958 removed came back (F976, meant to last until F971's quota planning
landed) for the pools with a window of a week or more, and refuses while
the tracked setting `pace_week_pools` is on
([pace week pools](/docs/rules/process/pace-week-pools-until-planning.md),
russ, 2026-11-14). Its spending is not
a question for russ, except as [when to notify russ](/docs/rules/process/push-notifications.md)
says; Main checks it in the 3-hourly pass of the
[orchestrator checklist](/docs/rules/checklist-orchestrator.md).
