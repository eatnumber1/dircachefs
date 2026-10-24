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
---

**Tri-state records.** A record mirroring the backing filesystem is
present, absent or unknown; a mutation sets it unknown before the
backing syscall and present or absent after; a failure leaves it unknown.
