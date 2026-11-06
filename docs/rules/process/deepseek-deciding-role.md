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
index_text: DeepSeek v4 pro (on any route, until the 30-unit evaluation replaces the seat; the prepaid credit entry ends 2026-11-24) carries deciding reviews, never of protocol, model, concurrency or guard steps; its FIX counts like any deciding reviewer's; in a deciding `dcfs-reviewer` round, a MERGE from a model whose latest screen fails the bar does not decide, and a later review of the same tree from a model whose latest screen passes decides (Main relaying russ, 2026-11-04; Main, 2026-11-06).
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
`docs/rules/index-protocol.md`), which stay on Opus. Its FIX counts like any
deciding reviewer's. In a deciding `dcfs-reviewer` round, a MERGE from a
model whose latest model-quality screen fails the bar the model-quality
foreman sets does not decide; a later review of the same tree from a model
whose latest screen passes decides. The rule follows the screen, not the
model (Main, 2026-11-06, under russ's ruling of 2026-11-05: "Ok. We can
remove the restriction and let Knuth refine as it goes."). A model the
screens have not measured keeps the seat its own rule gives it (Church's
reading, 2026-11-06: Main's decision names Opus, not yet scored, as a
deciding reviewer). On Knuth's rescored C2 screen (key 20 FIX, 8 MERGE;
Main, 2026-11-06, relaying Knuth; F562 adds the note's path), gpt-6.1-sol
caught 18 of 20 FIX with 1 false alarm in 8 and passes; DeepSeek v4 pro
caught 5 of 20, with no false alarm, and fails. kimi-k3's run stopped at
unit c22 and answered 12 of the 20 FIX units, catching 6 of them; until its
rerun is scored (Knuth plans it for 2026-11-24), Main holds its decision and
its MERGE is treated as DeepSeek's is (Main, 2026-11-06). So a DeepSeek or
kimi-k3 FIX stands, and its MERGE is followed by a deciding review from the
next entry of the `dcfs-reviewer` chain whose screen passes (Main,
2026-11-06: Sol first, then Opus, on agy then Max). Until F562 makes land
check this rule, the foreman whose deciding review is such a MERGE requests
the follow-up review itself; F532 removed land's second-MERGE check, and the
refusal of the excluded steps stays. kimi-k3 holds the same seat under
`kimi-deciding-role.md`.

Why: the blind F211 screen of 2026-11-04 gave 4 of 5 verdicts right on the
key as first written and 3 of 5 on the re-checked key
(`docs/plan/notes/model-quality-calibration-2026-11-04.md`, section 1), no
false FIX on either, though the screen cannot tell a reviewer from a
constant FIX, and missed a FIX on U4 (both keys) and on U1 (re-checked key);
it cost $0.81 for five units, about $0.16 a review
(`docs/plan/notes/f211-blind-screen-2026-11-04.md`). That screen
was too small to tell one model's MERGE from another's; the larger C2 screen
did, and the model-quality foreman refines the seat as measurements come in
(russ, 2026-11-05).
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
