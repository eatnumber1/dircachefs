---
id: rule-tri-state-records
kind: local
mechanized: none
audience: [author, style-review, correctness, protocol]
strength: rule
section: 1.8
order: 70
layout: bullet
title: Tri-state records
index: protocol
index_order: 10
index_text: Tri-state records: present, absent or unknown, set unknown before the backing syscall.
---

Before a mutation runs a backing syscall, the mutation must mark the record
unknown. When a mutation fails, the record must stay unknown.

<!-- background -->

**Tri-state records.** A record mirroring the backing filesystem is
present, absent or unknown; a mutation sets it unknown before the
backing syscall and present or absent after; a failure leaves it unknown.
