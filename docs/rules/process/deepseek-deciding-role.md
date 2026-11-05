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
index_text: DeepSeek v4 pro (on any route, until the 30-unit evaluation replaces the seat; the prepaid credit entry ends 2026-11-24) carries deciding reviews, never of protocol, model, concurrency or guard steps; its FIX and its MERGE count like any deciding reviewer's (Main relaying russ, 2026-11-04 and 2026-11-05).
---

**DeepSeek v4 pro carries deciding reviews, in a narrow role, on any route
(OpenCode Go, Ollama Pro, the prepaid DeepSeek credit) until the
model-quality foreman's evaluation on the 30-unit corpus
(`docs/plan/notes/model-quality-calibration-2026-11-04.md`, section 3)
replaces the seat with measured results; only the prepaid DeepSeek entry
ends on 2026-11-24, when it returns to last resort** (Main relaying russ,
2026-11-04: "Yes to your question about deepseek", to the proposal below;
Main's reading of russ's ruling, 2026-11-04: the 11-24 date is about the
prepaid credit as a stopgap until OpenCode Go Plus resets, not about the
seat; the Ollama entry: Main relaying russ, 2026-11-04: "I'm on Ollama Pro
now. It is perishable credit. Make sure it gets used."). This is an explicit
exception to "the DeepSeek credit pool is last in every chain"
(`docs/plan/efforts/observability/AGENTS.md`, Rulings) and to
`non-perishable-credits.md`: until 2026-11-24 the prepaid credit is treated
as perishable, so `spend-perishable-quota.md` applies.
`ollama-cloud/deepseek-v4-pro:0813`, `opencode-go/deepseek-v4-pro` and
`deepseek/deepseek-v4-pro` (the terms follow the model, not the provider:
Main relaying russ, 2026-11-04) may be the deciding reviewer of a
non-protocol step only: never a protocol, model, concurrency or guard step
(russ's list; the protocol part is the protocol row of `AGENTS.md` and
`docs/rules/index-protocol.md`), which stay on Opus. Its FIX and its MERGE
count like any deciding reviewer's (russ, 2026-11-05: "Ok. We can remove
the restriction and let Knuth refine as it goes."). The restriction was a
second reviewer for its MERGE, resting on the five-unit F211 screen; Knuth's
nit-round measurement shows single-pass misses for every model
(`docs/plan/notes/nit-rounds-2026-11-05.md`, branch knuth-nitround,
f79ab5605). F532 removed the second-MERGE check from
`review_verdict.judge` (F493, `tools/agents/README.md`); the refusal of the
excluded steps stays. kimi-k3 holds the same seat under `kimi-deciding-role.md`.

Why: the blind F211 screen of 2026-11-04 gave 4 of 5 verdicts right on the
key as first written and 3 of 5 on the re-checked key
(`docs/plan/notes/model-quality-calibration-2026-11-04.md`, section 1), no
false FIX on either, though the screen cannot tell a reviewer from a
constant FIX, and missed a FIX on U4 (both keys) and on U1 (re-checked key);
it cost $0.81 for five units, about $0.16 a review
(`docs/plan/notes/f211-blind-screen-2026-11-04.md`). That screen
was too small to tell one model's MERGE from another's, and the model-quality
foreman refines the seat as measurements come in (russ, 2026-11-05).
The Ollama entry is the same model on Ollama Pro's perishable credit; it
comes before the prepaid entry in the chain, because Ollama's credit expires
and the prepaid one does not, and Ollama allows 3 requests at once (both:
Main relaying russ, 2026-11-04). The chain entries are in
`~/.config/dcfs/model_chains.toml` and the meters in `pools.toml`. The
prepaid balance is read in dollars and the observability foreman (Lamport)
tells Main when it reaches $2 (Main relaying russ to Lamport, 2026-11-04);
the Ollama meter (`ollama_meter.py`) reads percent of the monthly allowance
used, which the observability foreman paces to a target near 95% spent at
the reset, not early exhaustion (Main relaying russ, 2026-11-04), and no $2
trigger applies to it. F355's canary of the Go models is a separate row.
