---
id: rule-deciding-reviewer
kind: local
mechanized: none
audience: [orchestrator]
strength: rule
section: deciding-reviewer
order: 10
layout: block
title: The deciding reviewer of each review chain
index: process
index_order: 719
index_text: The deciding reviewer is a deciding entry of its role's chain, with that chain's family term; for correctness Knuth decides on data and the same-family requirement is suspended until Knuth has enough (russ, 2026-11-20: "Knuth decides based on data, not precedent"; row F1180), style has none, rules is as rules-review.md says (Main, 2026-11-20, row F1178).
---

A review that decides whether a change lands comes from a deciding entry
of its role's chain in `tools/agents/config/model_chains.toml` (the
`models` list, not `non_deciding`), and the model meets that chain's
family term:

- **Correctness** (`dcfs-reviewer`): whether the model must be of another
  family than the author is Knuth's call on measured data, and is
  suspended until Knuth has enough of it (russ, 2026-11-20: "Knuth decides
  based on data, not precedent. If he doesn't have enough data, the same
  family requirement is provisionally suspended pending Knuth's data
  collection"). Row F1180 collects the data: same-family and other-family
  deciding verdicts against the findings that came later.
- **Style** (`dcfs-style-reviewer`): no family term is stated. Which model
  holds the seat is a seat choice, not a family term.
- **Rules** (`dcfs-rules-reviewer`): the term of
  [rules review](/docs/rules/process/rules-review.md).

Why one file for the three chains: their family terms differ, so a
single "another family" fits only correctness (Main, 2026-11-20, row
F1178). Who decides is its own subject, apart from what `non_deciding`
means ([chain non deciding](/docs/rules/orchestrator/chain-non-deciding.md)).

No check enforces it.
