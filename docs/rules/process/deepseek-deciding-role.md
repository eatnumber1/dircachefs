---
id: rule-deepseek-deciding-role
kind: local
mechanized: none
audience: [orchestrator]
strength: rule
section: deepseek-deciding-role
order: 10
layout: bullet
title: DeepSeek and kimi deciding role
index: process
index_order: 265
index_text: DeepSeek v4 pro (Ollama Pro credit first, then the prepaid credit until 2026-11-24) and kimi-k3 (after them) carry deciding reviews, never of protocol, model, concurrency or guard steps; their FIX is trusted, their MERGE needs a second reviewer (russ, 2026-11-04).
---

**DeepSeek v4 pro carries deciding reviews, in a narrow role: on the Ollama
Pro credit for as long as russ keeps the subscription, and on the prepaid
DeepSeek credit until the OpenCode Go month window resets on 2026-11-24**
(Main relaying russ, 2026-11-04: "Yes to your question about deepseek", to
the proposal below; the Ollama entry: Main relaying russ, 2026-11-04: "I'm
on Ollama Pro now. It is perishable credit. Make sure it gets used."). This
is an explicit exception to "the DeepSeek credit pool is last in every
chain" (`docs/plan/efforts/observability/AGENTS.md`, Rulings) and to
`non-perishable-credits.md`: until that reset the prepaid credit is treated
as perishable, so `spend-perishable-quota.md` applies.
`ollama-cloud/deepseek-v4-pro:0813`, `opencode-go/deepseek-v4-pro` and
`deepseek/deepseek-v4-pro` (the terms follow the model, not the provider:
Main relaying russ, 2026-11-04), and kimi-k3 (below), may be the
deciding reviewer of a non-protocol step only: never a protocol,
model, concurrency or guard step (russ's list; the protocol part is the
protocol row of `AGENTS.md` and `docs/rules/index-protocol.md`), which
stay on Opus. A FIX from it is trusted. A MERGE from it does not decide
until a second reviewer from another model family has recorded MERGE on
the same tree. The foreman whose deciding review is a DeepSeek MERGE
requests that second reviewer itself, and the reviewers note it in the
verdict (Main, 2026-11-04: not a hand-check by Main, which is clerk
work); land refuses the MERGE without it (F493:
`review_verdict.judge`, `tools/agents/README.md`).

Why: the blind F211 screen of 2026-11-04 gave 4 of 5 verdicts right on the
key as first written and 3 of 5 on the re-checked key (below), no false FIX
on either, and missed a FIX on U4 (first key) and on U1 (re-checked key); it
cost $0.81 for five units, about $0.16 a review
(`docs/plan/notes/f211-blind-screen-2026-11-04.md`). A model that never cried
wolf but missed defects earns trust for its FIX, not for its MERGE. The
Ollama entry is the same model on Ollama Pro's perishable credit; it comes
before the prepaid entry in the chain, because Ollama's credit expires and
the prepaid one does not, and Ollama allows 3 requests at once (both: Main
relaying russ, 2026-11-04). The chain entries are in
`~/.config/dcfs/model_chains.toml` and the meters in `pools.toml`. The
prepaid balance is read in dollars and the observability foreman (Lamport)
tells Main when it reaches $2 (Main relaying russ to Lamport, 2026-11-04);
the Ollama meter (`ollama_meter.py`) reads percent of the monthly allowance
used, which the observability foreman paces to a target near 95% spent at
the reset, not early exhaustion (Main relaying russ, 2026-11-04), and no $2
trigger applies to it. F355's canary of the Go models is a separate row.

**kimi-k3 holds the same seat on the same terms** (Main relaying russ,
2026-11-04: "For the Kimi question: yes I agree."): kimi-k3 on any provider
(`ollama-cloud/kimi-k3` and `opencode-go/kimi-k3` are in the chain) is a
deciding entry of `dcfs-reviewer` on the terms above (never a protocol,
model, concurrency or guard step; a FIX trusted; a MERGE needing a second
reviewer from another family), with three differences. On ollama-cloud the
seat runs while russ keeps Ollama Pro; on opencode-go it ends with the
OpenCode Go month window (2026-11-24), as DeepSeek's prepaid
entry does. "The DeepSeek credit pool is last in every chain" gives way
here: kimi-k3's entries come after the DeepSeek entries in each chain, so
DeepSeek is no longer last, because a kimi review costs
about $3.30 (Main's figure, relayed from russ, 2026-11-04; not measured)
against $0.16 for DeepSeek's, so most reviews go to DeepSeek.

Why: the model-quality foreman re-checked the F211 key, and the re-check
turned unit U1's key from MERGE to FIX; the other four stand; U2 was not
re-checked. On the re-checked key DeepSeek and kimi-k3 (Ollama) each got 3
of 5 verdicts, so the
five-unit screen cannot separate them
(`docs/plan/notes/model-quality-calibration-2026-11-04.md`, "Scores
against the re-checked key"; the F211 note's 4 of 5 above is the first
scoring). The land check of F493 matches `deepseek` in the model id only;
until F498 extends the land check to kimi (the second reviewer and the
`SENSITIVE_PATHS` refusal), neither is enforced for kimi: the foreman
requests the second reviewer and keeps protocol, model, concurrency and
guard steps off kimi-k3.
