---
id: rule-pace-week-pools-until-planning
kind: local
mechanized: none
audience: [orchestrator]
strength: rule
section: pace-claude-quota
order: 20
layout: bullet
title: Pace week pools until quota planning lands
index: process
index_order: 645
index_text: Temporary, until F971 (quota planning) lands: admission paces every perishable pool with a window of a week or more again, refusing a job whose draw would put the pool ahead of its line to the reset, on top of the ceiling and the holds (russ, 2026-11-14: "Yes, add back pacing until we have quota planning landed. Once that lands we don't need pacing anymore.").
---

**Until quota planning lands, week pools are paced** (russ, 2026-11-14,
answering whether F941's ceiling and holds should stand alone while F971 is
built: "Yes, add back pacing until we have quota planning landed. Once that
lands we don't need pacing anymore."). The case that asked it: the Gemini
week went from 66% to 88% in about 50 minutes (05:27Z to 06:14Z on
2026-11-15) with six days to its reset (Main 458); Carbon, the deciding
reviewer of another family for most steps, draws on the same pool.

- **What is paced**: every perishable pool with a window of a week or more,
  the `weekly` and `monthly` pools of `pools.toml`. As before F958, each
  pool runs on its line: the target by the share of its period gone (Main's
  decision, 2026-11-07, "each pool runs on its line, paced by admission"),
  the period being the pool's `period_hours`, else its `window_days`, else
  a week or 30 days by its kind. Admission (`tools/agents/admission.py`,
  `pace_refusal`) refuses a job whose draw, the points held for other jobs
  plus the job's own bound, would put the pool ahead of that line. The
  refusal is one of capacity (exit 1), so foreman defers the launch.
- **What is not paced**: five-hour (`session`) and `daily` windows (russ
  said week-long), the bought Anthropic API credit
  ([non-perishable credits](/docs/rules/process/non-perishable-credits.md)),
  the last `ramp_hours` before a reset (the Thursday ramp of
  [Claude quota](/docs/rules/process/pace-claude-quota.md)), and, as before
  F941, a deciding review of class 1 or of no class, which gates a landing.
- **What stays**: F941's ceiling (russ's reserve and the Thursday ramp), the
  holds of [Claude quota](/docs/rules/process/pace-claude-quota.md) and the
  physical checks. Pacing is an extra refusal on top of them.
- **It is temporary.** It ends when F971 (quota planning) lands, and F971's
  done condition includes deleting `pace_refusal`, its tests and this rule
  file in the same change (Main 459).
