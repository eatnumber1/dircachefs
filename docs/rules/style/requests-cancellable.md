---
id: rule-requests-cancellable
kind: local
mechanized: none
audience: [author, style-review, correctness, protocol]
strength: rule
section: 1.8
order: 100
layout: bullet
title: Requests are cancellable
index: protocol
index_order: 50
index_text: Requests are cancellable at interruption points (from phase 22).
---

**Requests are cancellable** (from phase 22): an operation over about
100 ms checks for interruption at safe points and has a cancellation
test.
