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
index_text: The deciding reviewer is a deciding entry of its role's chain, with that chain's family term; for correctness, whether it must be of another family than the author is Knuth's call on data and is suspended until Knuth has enough (russ, 2026-11-20: "Knuth decides based on data, not precedent"; row F1180), style has none, rules is the model rules-review.md names (Main, 2026-11-20, row F1178).
---

A review that decides whether a change lands comes from an entry of its
role's chain in `tools/agents/config/model_chains.toml`, not one marked
non-deciding, and the model meets that chain's family term (Main,
2026-11-20, row F1178, applying
[chain non deciding](/docs/rules/orchestrator/chain-non-deciding.md),
which russ accepted):

- **Correctness** (`dcfs-reviewer`): whether the model must be of another
  family than the author is Knuth's call on measured data, and is
  suspended until Knuth has enough of it (russ, 2026-11-20: "Knuth decides
  based on data, not precedent. If he doesn't have enough data, the same
  family requirement is provisionally suspended pending Knuth's data
  collection"). Row F1180 collects the data: same-family and other-family
  deciding verdicts against the findings that came later. Which models may
  decide alone is [one review bar](/docs/rules/process/one-review-bar.md).
- **Style** (`dcfs-style-reviewer`): no family term is stated.
- **Rules** (`dcfs-rules-reviewer`): the model
  [rules review](/docs/rules/process/rules-review.md) names.

Why one file for the three chains: their family terms differ, so no
single term fits all three (Main, 2026-11-20, row F1178). Who decides is
its own subject.

Row F1181 queues a check: `review_findings.py add` will refuse a deciding
review whose reviewer model is not in its role's `models` list in
`model_chains.toml`. The family term stays the reviewer's judgement.
