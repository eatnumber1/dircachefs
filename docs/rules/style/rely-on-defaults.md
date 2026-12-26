---
id: rule-rely-on-defaults
kind: local
mechanized: none
audience: [author, style-review]
strength: rule
section: 1.13
order: 10
layout: bullet
title: Rely on library defaults, and test them
index: code
index_order: 310
index_text: Rely on library defaults and test the ones we rely on (russ, 2026-10-18).
---

Production code must not restate a library default. A test must check each
library default that dcfs needs.

<!-- background -->

**Rely on a library default rather than restating it in production
code.** A test asserts every default dcfs relies on, so a library change
that flips one fails a test (russ, 2026-10-18: "Rely on defaults, but
test that our relied-upon defaults are true. That way prod code is
minimized while still having protections.").
