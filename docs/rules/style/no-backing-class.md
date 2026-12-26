---
id: rule-no-backing-class
kind: local
mechanized: none
audience: [author, style-review]
strength: rule
section: 1.6
order: 20
layout: block
title: No Backing class
index: code
index_order: 380
index_with: syscall-helpers-not-in-syscalls
index_note: (orchestrator ruling, 2026-10-11)
---

The backing layer must be free functions. The backing layer must not have a
`Backing` class.

<!-- background -->

**Decision, no `Backing` class (the orchestrator, 2026-10-11, at russ's
request).** The backing layer stays free functions over `Context &` (the
2026-10-07 ruling that `backing` folds into `dcfs`). Reasons: the
backing calls are already made in one place
(`backing_syscalls`, enforced by the build graph), which needs no object
to carry it; the testing seams exist (the `-Wl,--wrap` fault fakes and the
`ProtocolEvents` observer), and a virtual `Backing` would be a second
mechanism for the same thing; and the hot path gains nothing from
dispatch through an instance. Revisit when coroutines put per-request
state into the backing layer, or when a second backing kind (a network
filesystem reached differently) needs a different implementation behind
the same calls: those are the conditions under which an injected object
earns its place.
