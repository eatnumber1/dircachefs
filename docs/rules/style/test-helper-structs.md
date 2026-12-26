---
id: rule-test-helper-structs
kind: local
mechanized: none
audience: [author, style-review, correctness]
strength: rule
section: 2
order: 120
layout: bullet
title: A test helper reuses no production struct
index: tests
index_order: 90
index_text: A test helper does not reuse a production struct (orchestrator ruling, 2026-10-18).
---

A test helper must not use a production struct with an ignored field.

<!-- background -->

**A test helper does not reuse a production struct** whose extra fields it
would silently ignore (`guest.h`'s `Identity` is not `dcfs::Credentials`;
orchestrator ruling, 2026-10-18, from the 25.34 round-2 style review).
