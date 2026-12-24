---
id: rule-suite-wide-test-state
kind: local
mechanized: style_matcher:static_new_state
audience: [author, style-review, correctness]
strength: rule
section: 2
order: 50
layout: bullet
title: Suite-wide test state
index: tests
index_order: 250
index_text: Test conventions, split out of larger rules:
index_note: (orchestrator ruling, 2026-10-18)
---

Suite-wide state is a static `absl::NoDestructor<State>` reached through a
function, or a `::testing::Environment`; never a raw `new` pointer.

<!-- background -->

**Suite-wide state.** State that tests read is a static
`absl::NoDestructor<State>` reached through a function. A resource no test
reads (a mount that only has to exist) is a `::testing::Environment`.
Neither uses a raw `new` pointer (orchestrator ruling, 2026-10-18, from the
25.34 round-2 style review).
