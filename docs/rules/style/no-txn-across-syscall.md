---
id: rule-no-txn-across-syscall
kind: local
mechanized: none
audience: [author, style-review, correctness, protocol]
strength: rule
section: 1.8
order: 60
layout: bullet
title: No transaction spans a backing syscall
index: code
index_order: 150
index_with: context-first
---

Code must not hold a transaction or a statement cursor during a backing
syscall. An `AsCaller` scope must contain a single syscall.

<!-- background -->

**No transaction spans a backing syscall.** Backing I/O first, then one
short synchronous transaction (`ctx.db.Transaction(...)`); no statement
cursor held across a syscall; `AsCaller` wraps one syscall.
