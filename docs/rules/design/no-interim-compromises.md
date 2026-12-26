---
id: rule-no-interim-compromises
kind: local
mechanized: none
audience: [author, correctness]
strength: rule
section: no-interim-compromises
order: 10
layout: block
title: No interim compromises
index: code
index_order: 330
index_text: No interim compromises toward the coroutine design (russ, 2026-09-27).
---

Code must not contain complexity for the coroutine design.

<!-- background -->

**No interim compromises toward the coroutine design** (russ, 2026-09-27,
when the project was planned): the code today is simple, synchronous and
single-threaded, and reviewable in small chunks. It does not take on
complexity now for the sake of the planned coroutines and io_uring
architecture; the rules that do hold now are the ones listed under "Rules
that hold now so that coroutines need no redesign".
