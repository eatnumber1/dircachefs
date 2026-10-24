---
id: rule-test-first
kind: local
mechanized: none
audience: [author, style-review, correctness]
strength: rule
section: 2
order: 10
layout: bullet
title: Test first
---

**Test first.** Write the test, run it on the unchanged code, quote the
failure in the commit message, then fix. Never weaken a test to make it
faster or pass (`AGENTS.md`).
