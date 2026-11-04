---
id: rule-kimi-deciding-role
kind: local
mechanized: none
audience: [orchestrator]
strength: rule
section: kimi-deciding-role
order: 10
layout: bullet
title: kimi-k3 deciding role
index: process
index_order: 266
index_text: kimi-k3 holds a deciding seat on the DeepSeek terms, after the DeepSeek entries in the dcfs-reviewer chain (russ, 2026-11-04).
---

**kimi-k3 holds a deciding seat on the terms of
`deepseek-deciding-role.md`** (Main relaying russ, 2026-11-04: "For the Kimi
question: yes I agree."): kimi-k3 on any provider (`ollama-cloud/kimi-k3`
and `opencode-go/kimi-k3` are in the chain) is a deciding entry of
`dcfs-reviewer`, for the steps that rule allows and with the trust it gives
DeepSeek. Two differences: the end date, and where its entries sit in the
chain: `opencode-go/kimi-k3` holds the seat only until the OpenCode Go month
window resets on 2026-11-24, where `opencode-go/deepseek-v4-pro` has no end
date (the prepaid `deepseek/deepseek-v4-pro` entry ends that day too); and
the chain order: kimi-k3's entries come after the DeepSeek entries in the
`dcfs-reviewer` chain, because a kimi review costs more than a DeepSeek one
(Kimi K3 is $3.00 in and $15.00 out a million tokens,
`docs/plan/notes/kimi-deepseek-capacity-2026-11-04.md`), so most reviews go
to DeepSeek and "the DeepSeek credit pool is last in every chain"
(`docs/plan/efforts/observability/AGENTS.md`, Rulings) gives way here.

Why: the model-quality foreman re-checked the F211 key, and the re-check
turned unit U1's key from MERGE to FIX; U2 was not re-checked, and U3, U4
and K24 stand. On the re-checked key DeepSeek and kimi-k3 (Ollama) each got
3 of 5 verdicts, so the five-unit screen cannot separate them
(`docs/plan/notes/model-quality-calibration-2026-11-04.md`, "Scores against
the re-checked key"; the F211 note's 4 of 5 for DeepSeek was the first
scoring, on the old key). The land check of F493 matches `deepseek` in the
model id only; until F499 extends the land check to kimi (the second
reviewer and the `SENSITIVE_PATHS` refusal), neither is enforced for kimi:
the foreman requests the second reviewer, and keeps the protocol, model,
concurrency and guard steps off kimi-k3, as `deepseek-deciding-role.md`
excludes them.
