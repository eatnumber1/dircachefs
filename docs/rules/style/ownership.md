---
id: rule-ownership
kind: local
mechanized: none
audience: [author, style-review]
strength: rule
section: 1.2
order: 220
layout: bullet
title: Ownership
---

**Ownership**: an owned descriptor is a `FileDescriptor` (`dcfs/fd.h`), a
borrowed one an `int fd` parameter; scope-exit work is `absl::Cleanup`
(6 uses). In `dcfs/` only `syscalls.cc` calls `close()` by hand.
