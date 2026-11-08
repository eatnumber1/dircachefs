---
id: rule-tests-and-tooling-first
kind: local
mechanized: none
audience: [orchestrator]
strength: rule
section: tests-and-tooling-first
order: 10
layout: bullet
title: Tests and tooling first
index: process
index_order: 425
index_text: Within the order of work, tests, formal models and tooling come before the feature work they serve, and a step that proves a property missing comes before the step that adds it (russ, 2026-10-19 and 2026-11-07: "we need a strong product before we add more product").
---

**Tests, formal models and tooling come before the feature work they serve**
(russ, 2026-10-19, declining a milestone-first order that capped tooling:
"Tooling and tests saves us from maintenance headaches later. I want to
prioritize the tooling, and the tests. For example, in the TDD mindset, 12.16
should come before 25.10, to prove that atomicity is missing, then we
implement it and it goes green."; and the reason, 2026-11-07, relayed by
Main: "The philosophy here is that we need a strong product before we add
more product. Hence testing, modeling, and tooling before features.").
(Main's reading, 2026-11-07:) the three are one group ahead of features, with
no order among them. Within the [order of
work](/docs/rules/process/order-of-work.md), and still in dependency order, a
step that writes the failing test or model property goes before the step that
makes it pass.
