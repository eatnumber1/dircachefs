---
id: rule-no-globals
kind: local
mechanized: none
audience: [author, style-review, correctness]
strength: rule
section: 1.8
order: 20
layout: bullet
title: No globals, singletons or thread_local
index: code
index_order: 140
index_with: context-first
---

Code must not contain a mutable global, a singleton or a `thread_local`.

<!-- background -->

**No globals, singletons or `thread_local`** (0 of each; the one global
the daemon had, the backing door's poisoned flag, went with the door: russ,
2026-12-17). Shared
state lives in `Context` (`context.h:84`) or in an object the caller
owns. An immutable, stateless function-local object (an
`absl::NoDestructor` of a null object) is no shared state and is allowed; a
mutable one is not (Main, 2026-12-23).
