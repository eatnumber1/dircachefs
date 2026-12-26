---
id: rule-comments-invariants
kind: local
mechanized: none
audience: [author, style-review]
strength: rule
section: 1.9
order: 30
layout: bullet
title: Document invariants and footguns
index: style
index_order: 460
index_with: comments-self-explanatory
---

A comment must state a fact that a type does not express. A comment should
state a deliberate omission, a lock order, a kernel trap or a workaround.

<!-- background -->

**Document timeless invariants, footguns, and deliberate omissions.** Comments
are strictly reserved for things the type system cannot express:
- *Deliberate design omissions*: Why an obvious method or capability was
  intentionally excluded. `ReadOne` (dcfs/metadata_cache.cc) stops after the
  first row and does not step a second time to check for the end: a step per
  lookup is what the budget counts (test/qemu/guest/syscall_budgets.txt), and
  a lookup whose result cannot have more rows does not need it.
- *Concurrency & memory-ordering protocols*: dcfs is single-threaded today
  (docs/design.md). When threads or coroutines arrive, a non-obvious memory
  order or lock-ordering protocol gets its comment here, naming the other
  side of the pairing.
- *Subtle kernel / hardware caveats*: Traps, signal safety, or platform
  behaviors. `setfsuid(2)` reports no failure and returns the previous fsuid,
  so `fsuid()` passes -1 (which changes nothing) and reads the value back
  (bedrock/syscalls.h); `setfsuid()` checks that read-back.
- *Permanent bug workarounds*: Workarounds for infrastructure defects citing
  permanent trackers. Where the defect is a filesystem's behavior with no
  tracker, say what it does and what dcfs does about it: ext4 casefold
  (`chattr +F`) makes lookups case-insensitive, so dcfs refuses the
  `FS_IOC_SETFLAGS` that sets it (dcfs/dir_cache_fs.cc, step 23.7).
