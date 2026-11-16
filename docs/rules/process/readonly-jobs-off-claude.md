---
id: rule-readonly-jobs-off-claude
kind: local
mechanized: none
audience: [orchestrator]
strength: rule
section: readonly-jobs-off-claude
order: 10
layout: bullet
title: Readonly jobs off claude
index: process
index_order: 650
index_with: live-quota-readings
---

**Move every read-only job off the Claude plan when a pool allows it:**
reviews, investigations and audits go to agy's Claude/GPT pool first (same
models, separate quota), then to Gemini 4 Argon (whole-repository reading),
then to Gemini 3.8 Flash (volume reading). Only writing, and judgement
the agy models cannot be trusted with, stays on the Claude plan.

**Gemini 4 Hydrogen may take Flash's seats until Hydrogen's screen
finishes** (russ, 2026-11-16: "Gemini 4 Hydrogen is analogous to Gemini
Flash, but is more recent and so likely is better at the same token cost.
Any chains which currently use Flash can use Hydrogen instead (as a
provisional exception), and the provisional ends when Hydrogen's screening
is finished."). When the screen finishes, a seat keeps Hydrogen where it
passed and Flash returns where it failed; `docs/plan/followups/F1016.tsv`
tracks the screen.
