---
id: rule-pace-week-pools-until-planning
kind: local
mechanized: //tools/agents:admission_test
audience: [orchestrator]
strength: rule
section: pace-claude-quota
order: 20
layout: bullet
title: Week-pool pacing is one tracked setting until it is deleted
index: process
index_order: 645
index_text: The week-pool pacing F976 added back sits behind one tracked setting, `pace_week_pools` (russ re-enabled it, 2026-11-16: "Do it. Re-enable pacing"; 2026-11-17: "Once I use the reset I want the protections re-enabled"); on its date (russ, relayed in Main 516: "Dec 15th sounds good") F985 has Main ask russ whatever the value, since deleting pacing is switching it off for good, which is russ's call (russ, 2026-11-20: "Off is mine"; its application to the date is the reading, not russ's words), and on russ's yes F985 deletes it (russ, relayed in Main 503: "When we remove pacing, let's initially just disable it, with a future date to delete it. That way we don't have to build it again if it becomes needed.").
---

**Superseded on 2026-11-29** by
[the quota line](/docs/rules/process/pace-claude-quota.md) (russ,
2026-11-29: "You can delete the old code"): the setting `pace_week_pools`
and every exemption below are no longer read by admission. This file goes
with the old code.

**Week-pool pacing is one tracked setting until it is deleted.**
F976 added it back until quota planning landed (russ, 2026-11-14:
"Yes, add back pacing until we have quota planning landed. Once that lands
we don't need pacing anymore."; Main's paraphrase of the question: whether
F941's ceiling and holds should stand alone while F971 is built). The case
that asked it: the Gemini week went from 66% to 88% in 47 minutes (05:27Z to
06:14Z on 2026-11-15, the evening of 2026-11-14 PT) with six days to its
reset (Main 458); Carbon, the deciding reviewer of another family for most
steps, draws on the same pool. Quota planning (F971) landed and switched
pacing off behind one tracked setting, not deleted (russ, relayed in Main
503: "When we remove pacing, let's initially just disable it, with a future
date to delete it. That way we don't have to build it again if it becomes
needed."). russ turned it back on 2026-11-16 ("Do it. Re-enable
pacing"), and again on 2026-11-17 after the Max weekly reset
("Once I use the reset I want the protections re-enabled").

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
- **What is not paced**: five-hour (`session`) and `daily` windows (Main 458
  asked about week pools; Main's reading), the bought Anthropic API credit
  ([non-perishable credits](/docs/rules/process/non-perishable-credits.md)),
  the last `ramp_hours` before a reset (the Thursday ramp of [Claude
  quota](/docs/rules/process/pace-claude-quota.md)), and a deciding review of
  any class, which is on a change's path to landing. russ chose the option
  that the other-family second review may pass the pace line as the deciding
  reviews do (Main's wording of the option, not russ's words), saying "Yes,
  apply now" (2026-11-20, relayed by Main 861). That this extends to a
  deciding review of every class on a change's path to landing is Main's
  ruling, not russ's words (Main, 2026-11-20, in the words quoted below).
  While the second review is suspended as a merge gate, a second is paced
  as [a second reviewer](/docs/rules/orchestrator/second-reviewer.md)
  says, and what follows on seating a second applies only when the gate
  does. A second review on a model no reviewer chain lists as deciding
  cannot carry `--deciding-review`: `foreman.deciding_refusal` refuses it
  there (exit 2), and without it the review never reaches
  `week_pace_exempt` as deciding, so it is paced. So, when the gate
  applies, a second review meant to pass the line is seated on a deciding
  entry of another family (Main's reading, not russ's words). A model russ
  grants the seat ([one review bar](/docs/rules/process/one-review-bar.md))
  passes the line only once a reviewer chain lists it as a deciding entry.
  It is a stopgap, deleted with pacing by F985 (Main 877, 2026-11-20:
  "admission.pace_refusal's exemption changes from 'a deciding review of class
  1 or of no class' to 'an open outage row covers the item, or it is on a
  change's path to landing', test first, ... It is temporary and deleted with
  pacing."). The path is derived, not flagged (Main 878, 2026-11-20: "derive
  it, don't flag it ... Until the item naming lands, the stopgap's path half
  reads --deciding only, as today."): until F948 names work items,
  `--deciding` alone names that path (`admission.week_pace_exempt`). A
  coordinator's turn is not such a review, so a deciding turn keeps the gate
  of class 1 or of no class (Main 898, 2026-11-20: "877/878 exempt a review on
  a change's path to landing, not coordinator turns, and free text must never
  grant an exemption. Scope the class-independent exemption to non-turn jobs
  ... keep class in (None, 1) for turn/*"). A turn's `--deciding` comes from
  the coordinator's role in the roles table, from wake commands and from the
  first line of a message (`foreman_session.admission_refusal`). Work an open
  outage covers is already exempt: `admit` returns before any pace line
  (F998). The API credit's pace line is not this setting's
  (`pace_week_pools` does not switch it). Which runs count as part of a
  deciding review, and how the credit's line treats one, is in
  [A foreman run of a deciding review may carry --deciding-review](/docs/rules/process/deciding-review-runs.md).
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
  pacing, and holds whether pacing is on or off (Main 514):
  [its own rule file](/docs/rules/process/one-screen-per-unchained-pool.md).
- **A coordinator's turn that dispatches to an idle worker pool passes
  the line** (F1263). The line refused every turn over it, so the turns
  that would route work to pools with room waited while those pools'
  quota perished (Concierge, 2026-11-28 13:55 PST: Yubaba idle,
  Cloudflare daily at 0%, ChatGPT Plus 23% against a line of 44.5%,
  OpenCode Go's week 40% against 84%), which defeats the dependency hold
  of [Claude quota](/docs/rules/process/pace-claude-quota.md). russ,
  2026-11-28, chose the option "Exempt dispatching turns" (row F1263; its
  description, Main's wording, not russ's words: a coordinator turn
  passes the week-pool pace line while one of its workers' pools sits
  idle with fit work queued; the ceiling still applies). Main bounded it
  the same day (row F1263), since, in Main's reading, "Nearly every
  coordinator delegates through chains that draw Yubaba, Cloudflare, Go
  or Plus, and some pool of those is idle most of the time", so the
  unbounded option "exempts almost every turn, and pacing is lost". The
  bounds: (1) "An exempt turn takes, while it runs, the slot of the idle
  pool it's exempt for, so a second turn isn't exempt for the same
  slot", and (2) "A coordinator whose last exempt turn for a pool
  launched no job there (from the dispatch ledger) isn't exempt for that
  pool again until a turn of it does launch there" (per coordinator
  since F1264, below); "the turns that
  could do so are its ordinary paced turns, which still run whenever the
  week is under its line". How admission knows it is Erlang's reading,
  modelled in `formal/admission_dispatch_pace.tla`
  (`formal/README-admission-dispatch-pace.md`,
  `admission.idle_worker_pools`): the turn's seat is named by
  `--session-state`; its queued messages are the fit work; a worker pool
  is one a chain entry draws and the turn does not, with a free slot, an
  unmarked chained model that would fit under the ceiling and line of
  every pool it draws, and a known drainer; a launch names its turn by
  `DCFS_TURN_RESERVATION`. F1264, in Main's words, not russ's (Main,
  2026-11-28, row F1264, on F1263's live sighting): "co-drawn windows
  should count as one idle slot, not two", and "A pool that no fit job
  can actually draw shouldn't count as idle with room". So the pools a
  chained model draws together are one slot, which an exempt turn for
  any of them holds, and which a turn whose own model draws one of them
  takes for itself (Main, 2026-11-28, row F1264: "a pool whose slot the
  judged turn itself takes isn't free for it"); a chained model whose
  route refuses every run (`api_route.refusal`, the check foreman's
  `ApiRoute.refusal` makes) gives its pool no room; so does an `api/`
  model whose ledger or key file has no path (HOME unset), so that the
  turn goes ahead without that exemption rather than getting no answer
  (Erlang's reading, 2026-11-28, row F1264, not Main's words). The F1264
  outage made bound (2) per coordinator (Main,
  2026-11-28, row F1264, on russ's "Yes, use outages as needed to get it
  done asap" the same day): "one exempt turn per coordinator across all
  pools, until a turn of it launches work on any idle pool", since
  "Bound 2 is per pool today, so each coordinator gets a free turn for
  every idle pool". A launch feeds the coordinator only when it draws a
  chained pool its turn does not draw itself
  (`admission._record_dispatch`, `Ledger.fed`); a launch on the seat
  alone feeds nothing (Erlang's reading of "idle pool", not Main's
  words).
  A turn whose drainer is gone holds no slot, and a drainer's stat that
  is malformed or cannot be read is no answer, as for a reservation's
  holder. The ceiling and the chain holds still refuse the turn.
- **Erlang's work is paced like any other** when pacing is on: F984
  exempted it until quota planning (russ, 2026-11-15: "Make sure the
  exemption is removed once we have quota planning"), and F971 removed
  the exemption.
- **What stays**: F941's ceiling (russ's reserve and the Thursday ramp), the
  holds of [Claude quota](/docs/rules/process/pace-claude-quota.md) and the
  physical checks. Pacing is an extra refusal on top of them.
- **It is a setting, then deleted.** `pace_week_pools` in the tracked
  `tools/agents/config/admission.toml` switches it
  (`admission.pacing_on`); that file holds the value, and
  `admission_test.PacingSwitchTest` pins it. A rule or docstring does not
  state its current value (one home for the value, as [rules homed
  once](/docs/rules/agents/rules-homed-once.md) asks of a rule; the
  reading, not russ's words). Settings that cannot be read, or a value
  that is not a boolean, pace (Erlang's reading, as for `mark_chained`: no
  answer about the switch is no exemption). Turning pacing off is russ's
  call alone, and Main may turn it on (russ, 2026-11-20, choosing between
  options: "Off is mine; Main may turn it on"). russ's principle
  (2026-11-20): "The principle behind me turning off pacing is that my
  schedule is variable and I may turn it off during periods when I will be
  available and anticipate upcoming unavailability when it will be on."
  The reading, not russ's words: whether pacing is off follows russ's
  availability, which only russ knows. A change of the value sets
  `pace_week_pools` and changes that test class to match. On
  `date:2026-12-15` (russ, relayed in Main 516: "Dec 15th sounds good"),
  F985 has Main ask russ whatever the value: deleting pacing is switching
  it off for good, which is russ's call ("Off is mine"; its application to
  the date is the reading, not russ's words). On russ's yes, F985 deletes
  `admission.pace_refusal`, its stopgap `week_pace_exempt`, its setting, its
  tests (`PaceTest` and the F976 cases in `AgyRoutesTest`), this file and
  whatever else row F985 lists. The one-screen limit, `chained_pools`,
  `mark_chained` and `check`'s `--chains` stay.
