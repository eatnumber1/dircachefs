---
id: rule-test-comments
kind: local
mechanized: none
audience: [author, style-review, correctness]
strength: rule
section: 2
order: 20
layout: bullet
title: A test comment has no step number
index: tests
index_order: 210
index_text: A test comment does not start with its step number (russ, 2026-10-17), and a test ported from a script is named by a behavior sentence (orchestrator ruling, 2026-10-18).
---

**A test comment does not start with its step number.** The test name
states the behavior and the commit names the step (russ, 2026-10-17).
Existing prefixes go when the test is touched.
