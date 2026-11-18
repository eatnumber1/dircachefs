---
id: rule-pace-week-pools-until-planning
kind: local
mechanized: //tools/agents:admission_test
audience: [orchestrator]
strength: rule
section: pace-claude-quota
order: 20
layout: bullet
title: Week-pool pacing is off until it is deleted
index: process
index_order: 645
index_text: Since F971 (quota planning) landed, the week-pool pacing F976 added back is off behind one tracked setting, and F985 deletes it on its date unless it is turned back on (russ, relayed in Main 503: "When we remove pacing, let's initially just disable it, with a future date to delete it. That way we don't have to build it again if it becomes needed.").
---

**Week-pool pacing is off until it is deleted.** F976 added it back until
quota planning landed (russ, 2026-11-14:
"Yes, add back pacing until we have quota planning landed. Once that lands
we don't need pacing anymore."; Main's paraphrase of the question: whether
F941's ceiling and holds should stand alone while F971 is built). The case
that asked it: the Gemini week went from 66% to 88% in 47 minutes (05:27Z to
06:14Z on 2026-11-15, the evening of 2026-11-14 PT) with six days to its
reset (Main 458); Carbon, the deciding reviewer of another family for most
steps, draws on the same pool. Quota planning (F971) landed, and pacing is
now off behind one tracked setting, not deleted (russ, relayed in Main 503:
"When we remove pacing, let's initially just disable it, with a future date
to delete it. That way we don't have to build it again if it becomes
needed.").

How to apply while `pace_week_pools` is on (Main's reading, 2026-11-14, of
"add back pacing": the pre-F941 pace line, not russ's words):

- **What is paced**: every perishable pool with a window of a week or more,
  the `weekly` and `monthly` pools of `pools.toml`. As before F958, each
  pool runs on its line: the target by the share of its period gone (Main's
  decision, 2026-11-07, which F958 replaced: "each pool runs on its line,
  paced by admission"; see `docs/plan/followups/F958.tsv`), the period
  being the pool's `period_hours`, else its `window_days`, else a week or
  30 days by its kind. Admission (`tools/agents/admission.py`,
  `pace_refusal`) refuses a job whose draw, the points held for other jobs
  plus the job's own bound, would put the pool ahead of that line. The
  refusal is one of capacity (exit 1), so foreman defers the launch.
- **One job at a window's start** (Main's ruling in Main 630, 2026-11-18:
  "the line must admit at least one job at the start of a window, e.g.
  never below one job's cost"; F1082): admission compares the draw with
  the larger of that line and the job's own bound, so at the start of a
  window, where the line and the reading are 0, one job fits and a second
  waits for the line.
- **What is not paced**: five-hour (`session`) and `daily` windows (Main
  458 asked about week pools; Main's reading), the bought Anthropic API credit
  ([non-perishable credits](/docs/rules/process/non-perishable-credits.md)),
  the last `ramp_hours` before a reset (the Thursday ramp of
  [Claude quota](/docs/rules/process/pace-claude-quota.md)), and, as before
  F941, a deciding review of class 1 or of no class, which gates a landing.
- **A pool no chain draws is not paced** (russ, 2026-11-15, relayed by Main
  in Main 463 to Erlang, verbatim: "I want Knuth driving all applicable
  screens in parallel. He's not exempt from our pacing rules, but for a pool
  like Minimax and Cloudflare which is entirely unused otherwise, he's the
  pacing rule should be that he is free to spend without limit until a model
  becomes part of a chain"). Main's reading (Main 463 to Erlang): pacing
  applies to a pool only while some entry of `model_chains.toml`, deciding
  or not, draws on it (`chained_pools`); until then its jobs are admitted up
  to the physical checks and the pool's own ceiling (the reading keeps the
  ceiling against "without limit"). `check` reads the chain file each time
  (`--chains`, else as `model_chain.py`), so the exemption ends by itself
  when a screen passes and its model joins a chain; a chain file it cannot
  read exempts nothing.
  Cloudflare's own limits stay: the free daily neurons, never the prepaid
  credit (Main 463 to Erlang; `docs/plan/followups/F973.tsv`).
- **One screen at a time on such a pool** is russ's own screen rule, not
  pacing, and stays while pacing is off (Main 514):
  [its own rule file](/docs/rules/process/one-screen-per-unchained-pool.md).
- **Erlang's work is paced like any other** when pacing is on: F984
  exempted it until quota planning (russ, 2026-11-15: "Make sure the
  exemption is removed once we have quota planning"), and F971 removed
  the exemption.
- **What stays**: F941's ceiling (russ's reserve and the Thursday ramp), the
  holds of [Claude quota](/docs/rules/process/pace-claude-quota.md) and the
  physical checks. Pacing is an extra refusal on top of them.
- **It is off, then deleted.** `pace_week_pools` in the tracked
  `tools/agents/config/admission.toml` switches it (`admission.pacing_on`)
  and is `false`; settings that cannot be read, or a value that is not a
  boolean, pace (Erlang's reading, as for `mark_chained`: no answer about
  the switch is no exemption). Turned back on, pacing refuses as this file
  describes. Turning it back on is Main's or russ's call (Erlang's reading
  of Main 503, not russ's words); it lands as one
  change that sets `pace_week_pools = true` and changes
  `test_the_tracked_setting_is_off` to match. F985 deletes
  `admission.pace_refusal`, its setting, its tests (`PaceTest` and the F976
  cases in `AgyRoutesTest`) and this file on `date:2026-12-15` (russ,
  relayed in Main 516: "Dec 15th sounds good"), unless pacing is on then,
  in which case F985 asks Main; the one-screen limit, `chained_pools`,
  `mark_chained` and `check`'s `--chains` stay.
