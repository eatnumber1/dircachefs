---
id: rule-deepseek-deciding-role
kind: local
mechanized: none
audience: [orchestrator]
strength: rule
section: deepseek-deciding-role
order: 10
layout: bullet
title: DeepSeek credit deciding role
index: process
index_order: 265
index_text: The prepaid DeepSeek credit carries deciding reviews until 2026-11-24, never of protocol, model, concurrency or guard steps; its FIX is trusted, its MERGE needs a second reviewer (russ, 2026-11-04).
---

**The prepaid DeepSeek credit carries deciding reviews until the OpenCode Go
month window resets on 2026-11-24, in a narrow role** (Main relaying russ,
2026-11-04: "Yes to your question about deepseek", to the proposal below).
This is an explicit exception to "the DeepSeek credit pool is last in every
chain" (`docs/plan/efforts/observability/AGENTS.md`, Rulings) and to
`non-perishable-credits.md`: until that reset the credit is
treated as perishable, so `spend-perishable-quota.md` applies.
`deepseek/deepseek-v4-pro` may be the deciding reviewer of a non-protocol step
only: never a protocol, model, concurrency or guard step (russ's list; the
protocol part is the protocol row of `AGENTS.md` and
`docs/rules/index-protocol.md`), which stay on Opus. A FIX from it is trusted.
A MERGE from it does not decide until a second reviewer from another model
family has recorded MERGE on the same tree. The foreman
whose deciding review is a DeepSeek MERGE requests that second reviewer
itself, and the reviewers note it in the verdict (Main, 2026-11-04: not a
hand-check by Main, which is clerk work); land refuses the MERGE without it
(F493: `review_verdict.judge`, `tools/agents/README.md`).

Why: the blind F211 screen of 2026-11-04 gave 4 of 5 verdicts right, no false
FIX, about $0.16 a review, and one missed FIX (unit U4)
(`docs/plan/notes/f211-blind-screen-2026-11-04.md`). A model that never cried
wolf but once missed a defect earns trust for its FIX, not for its MERGE. The
chain entry is in `~/.config/dcfs/model_chains.toml` and the balance meter in
`pools.toml`. The orchestrator tells Main when the balance reaches $2 (Main
relaying russ, 2026-11-04). F355's canary of the Go models is a separate row.
