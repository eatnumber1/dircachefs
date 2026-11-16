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
then to Gemini 3.8 Flash (volume reading; Gemini 4 Hydrogen may take its
seats, as [model choice](/docs/rules/process/model-choice.md) says). Only
writing, and judgement the agy models cannot be trusted with, stays on the
Claude plan.
