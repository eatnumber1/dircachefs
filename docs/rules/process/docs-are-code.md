---
id: rule-docs-are-code
kind: local
mechanized: none
audience: [author, orchestrator]
strength: rule
section: docs-are-code
order: 10
layout: block
title: Docs are code
index: process
index_order: 98
index_text: Docs are code, so the project's rules on code quality apply to them, because docs steer AI behavior (russ, 2026-11-07: "Docs are code exists because it controls AI behavior and I want project rules about code quality to apply to the code AIs use too.").
---

**Docs are code: the project's rules on code quality apply to docs too**
(russ, 2026-11-01: "docs are code"). Why (russ, 2026-11-07): "Docs are code
exists because it controls AI behavior and I want project rules about code
quality to apply to the code AIs use too. Ultimately I want to have a high
quality bar for docs so that we don't amplify slop or falsehoods in our
documentation, and don't waste context on useless repetitions of the same
thing."

History. On 2026-11-01 russ ended the docs-only exemptions to the merge
gate: every merge, docs included, needs a passing pre-merge record for its
exact tree ([broken main blocks merges](/docs/rules/process/broken-main-blocks-merges.md);
`docs/plan/followups.tsv` row F338, merged 892ec26f). On 2026-11-05 russ
ended the exemption that let nit and docs fixes merge without another review round
(russ, 2026-11-05: "Docs are code for agents and it's important to get it
right since it's so unstructured."; row F369, superseded;
[reviewed slices](/docs/rules/process/reviewed-slices.md) item 3).
(Main's decision, 2026-11-07, in its message relaying russ's purpose; row
F652:) an exemption Fagan proposed for changes that touch only the ledgers
is withdrawn.
