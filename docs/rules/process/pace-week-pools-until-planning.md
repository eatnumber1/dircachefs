---
id: rule-pace-week-pools-until-planning
kind: local
mechanized: //tools/agents:admission_test
audience: [orchestrator]
strength: rule
section: pace-claude-quota
order: 20
layout: bullet
title: Pace week pools until quota planning lands
index: process
index_order: 645
index_text: Temporary, until F971 (quota planning) lands: admission again paces every perishable pool with a window of a week or more that some model_chains entry draws, refusing a job whose draw would put the pool ahead of its line to the reset, on top of the ceiling and the holds (russ, 2026-11-14: "Yes, add back pacing until we have quota planning landed. Once that lands we don't need pacing anymore.").
---

**Until quota planning lands, week pools are paced** (russ, 2026-11-14:
"Yes, add back pacing until we have quota planning landed. Once that lands
we don't need pacing anymore."; Main's paraphrase of the question: whether
F941's ceiling and holds should stand alone while F971 is built). The case
that asked it: the Gemini week went from 66% to 88% in 47 minutes (05:27Z to
06:14Z on 2026-11-15, the evening of 2026-11-14 PT) with six days to its
reset (Main 458); Carbon, the deciding reviewer of another family for most
steps, draws on the same pool.

How to apply (Main's reading, 2026-11-14, of "add back pacing": the pre-F941
pace line, not russ's words):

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
- **One screen at a time on such a pool** (russ, 2026-11-15, relayed by Main
  in Main 466 to Erlang, verbatim: "Knuth should probably do one screen at a
  time per pool or he'll burn through all the quota before any model
  passes"). Main's reading (Main 466 to Erlang): on a pool no chain draws,
  screens are unpaced but run one at a time per pool. Admission
  (`screen_refusal`) sees the screens that run: the foremen
  `screen_driver.py` starts with `--parent F158`, read from `/proc`
  (`check --running-from-proc`). It is not told whether the job it judges
  is a screen, so on such a pool it refuses any job while a screen runs
  there; the only jobs there are screens (this file's reading of russ's
  "entirely unused otherwise"). The refusal is one of capacity (exit 1),
  so foreman defers the launch.
- **Erlang's work is not paced** (russ, 2026-11-15: "Ok to exempting
  Erlang now. Make sure the exemption is removed once we have quota
  planning"; row F984). Pacing had deferred Erlang, the owner of the quota
  work it waits for. Admission passes a job whose coordinator is Erlang (in
  `admission.pace_refusal`, so the exemption goes when F971 deletes it),
  including, by Main's reading (2026-11-15: "work on Erlang's behalf is
  Erlang's work"), a turn that runs under Erlang's name by priority
  inheritance and the runs it starts. While Erlang is class 3, the worst
  class, no turn inherits his name, so today only Erlang's own turns and
  runs are exempt. The ceiling, the holds and the physical checks still
  refuse him.
- **What stays**: F941's ceiling (russ's reserve and the Thursday ramp), the
  holds of [Claude quota](/docs/rules/process/pace-claude-quota.md) and the
  physical checks. Pacing is an extra refusal on top of them.
- **It is temporary.** It ends when F971 (quota planning) lands. F971's
  done condition (`docs/plan/followups/F971.tsv`) includes deleting
  `admission.pace_refusal`, its tests (`PaceTest` and the F976 cases in
  `AgyRoutesTest`) and this rule file in the same change (Main 459), and
  with them the Erlang exemption inside `pace_refusal` and
  `PaceTest.test_erlangs_work_is_not_paced_until_f971` (F984).
  Whether one screen at a time per pool outlives pacing (`screen_refusal`,
  `is_screen`, `SCREEN_PARENT`, `running_models`' `screens_only`,
  `running_screens` and their tests) is asked of Main and recorded as open
  in F971; until Main rules, F971 keeps them, and with them
  `chained_pools`, `mark_chained` and `check`'s `--chains`, which
  `screen_refusal` reads through each pool's `chained`, and rehomes the
  bullet "One screen at a time on such a pool" in a rule file of its own.
  This file's reading: if Main rules that the screen limit ends with
  pacing, `chained_pools`, `mark_chained`, `--chains` and all of
  `UnchainedPaceTest` go with it.
